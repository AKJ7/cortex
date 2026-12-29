# Aliases and external commands {#extending}

cx can be extended without changing cx: aliases shorten commands you type
often, and any `cx-<name>` program becomes `cx <name>`.
The repository's
[`examples/21-aliases-and-commands`](https://github.com/AKJ7/cortex/tree/master/examples/21-aliases-and-commands)
has both: aliases in its `.cx/config.toml` and a `cx-stats` script.

## Aliases

```toml
# ~/.config/cx/config.toml or .cx/config.toml
[alias]
br = "build --release"                  # a string is split on whitespace
t = ["test", "--features", "full"]      # a list is passed as it is
```

```console
$ cx br              # runs `cx build --release`
$ cx t -- --verbose  # arguments after the alias are appended
$ cx help br
`br` is an alias for `cx build --release`
```

- **Built-in commands win.** An alias named like one (`build = "run"`) is
  ignored, with a warning when that command runs.
- **No aliases of aliases.** An alias must start with a command (built in or
  external), not with another alias, so expansion can never loop.
- An alias can run an external command (`hi = "hello --loud"`).
- Aliases merge like other settings: a project's `.cx/config.toml` adds to
  and replaces the ones in your user file. `cx config set alias.br "build
  --release"` writes one.

## External commands

When `cx <name>` is neither a built-in command nor an alias, cx runs the
program `cx-<name>` (on Windows `cx-<name>.exe`), so tools can be written
outside cx and still feel like part of it:

```console
$ cx deny check       # runs `cx-deny check`
$ cx help deny        # runs `cx-deny --help`
$ cx --list           # built-in commands, aliases and the cx-* programs found
```

cx looks for the program in these directories, in order:

1. the directories in `PATH`; empty and relative entries are skipped, so a
   program in the current directory never runs as a cx command;
2. `cx install`'s `bin` directory (`~/.local/bin`, or `$CX_INSTALL_ROOT/bin`),
   so `cx install cx-foo` is all it takes to add a command;
3. `<CX_HOME>/bin`.

Everything after the name is passed on unchanged, and the program's exit code
becomes cx's. A failing external command is not a cx error, so cx prints
nothing on top of the program's own messages. A mistyped name gets a
suggestion:

```console
$ cx buidl
error: no such command `buidl`; did you mean `build`? (see `cx --list`)
```

### What the program gets

cx's global options (`--color`, `--offline`, `-v`, `-q` before the name) are
passed on as environment variables:

| Variable | Value |
| --- | --- |
| `CX` | the absolute path of the cx that started the program; run cx through it |
| `CX_HOME` | cx's cache directory |
| `CX_TERM_COLOR` | `auto`, `always` or `never`: the color choice in effect |
| `CX_OFFLINE` | `1` when cx runs offline (`--offline`, `net.offline` or `CX_OFFLINE`) |
| `CX_VERBOSE` | `1` with `-v` |
| `CX_QUIET` | `1` with `-q` |

### Reading cx's results

A program should read cx's machine-readable output, never its human output,
which changes between versions:

- `"$CX" metadata` prints one JSON document with the resolved packages,
  their targets and the build paths (`format_version` says which format it
  is);
- `--message-format json` makes `build`, `check`, `run`, `test` and others
  write [one JSON object per line](output.md) to stdout.

## Settings for tools: `[package.metadata]`

Tools need a place for their settings. `[package.metadata]` and
`[workspace.metadata]` are tables cx never interprets and never warns about,
at any depth:

```toml
[package.metadata.cx-bloat]
ignore = ["third_party/*"]

[package.metadata.docs]
logo = "docs/logo.png"

[workspace.metadata.release]
tag-prefix = "v"
```

- **Reading them:** `cx metadata` has each package's table as `metadata`, and
  the workspace's as `workspace_metadata` (JSON; `null` when there is none).
  `workspace = true` doesn't apply inside them: a tool decides itself whether
  to read the workspace's table.
- **Publishing:** `cx package` keeps them in the archived `cx.toml`; the index
  entry leaves them out.
- **`metadata.cx`** is cx's own, for opting out of optional checks, and its
  keys are checked: `used-dependencies` and `skip-feature-sets` (see
  [Unused dependencies](dev-tools.md#unused-dependencies)), and
  `semver-check-exclude` (see
  [Leaving headers out](publishing.md#leaving-headers-out)).

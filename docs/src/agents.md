# Coding agents {#agents}

More and more builds are run by coding agents rather than by people at a
terminal. cx gives them what they need without parsing its human output:
exit codes that say what failed, an MCP server, a machine-readable
reference of the installed cx, agent skills that match it, and packages'
usage notes.

## Exit codes

Every error has a kind, and each kind has its own exit code, so an agent
or a CI script can tell a compile error from a resolution failure without
reading stderr:

| Code | Kind | Meaning |
| --- | --- | --- |
| `0` | `success` | |
| `1` | `other` | any other error |
| `2` | `usage` | an unknown command or option, a bad argument |
| `3` | `invalid-manifest` | an invalid `cx.toml` or configuration file, or no `cx.toml` |
| `4` | `resolution-failed` | the dependencies could not be resolved (the solver's report follows) |
| `5` | `network` | a network or registry error, including what `--offline` can't find in the cache |
| `6` | `build-failed` | configuring, compiling or linking failed (also `cx check`'s errors) |
| `7` | `tests-failed` | tests failed |
| `8` | `lockfile-changed` | `--locked` would change `cx.lock` (or `cx-conan.lock`, `cx-xmake.lock`) |
| `9` | `audit-findings` | `cx audit` found advisories or policy violations |

- **The first cause counts:** a registry that can't be reached while
  building is `5`, not `6`.
- **Programs' own codes:** `cx run`, `cx bench`, `cx fuzz` and
  [external commands](extending.md) exit with the program's code, which
  may be any number.
- **JSON:** with `--message-format json`, the last line is
  `{"reason":"exit","format_version":1,"code":6,"kind":"build-failed"}`
  (see [Build output and JSON](output.md)).
- **Scripts that check `!= 0`** work as before. A failed `cx test` used to
  exit with ctest's own code (8); it is now 7.

```sh
cx build --locked
case $? in
  0) ;;
  6) echo "compile error" ;;
  8) echo "cx.lock is out of date: run cx lock and commit it" ;;
  *) echo "something else failed" ;;
esac
```

## MCP server

`cx mcp` is a [Model Context Protocol](https://modelcontextprotocol.io)
server, so an agent can call cx's commands as tools instead of running them
in a shell. Register it with the agent, for the project:

```sh
claude mcp add cx -- cx mcp          # Claude Code
```

or in an `.mcp.json` (Claude Code, and other clients that read one):

```json
{ "mcpServers": { "cx": { "command": "cx", "args": ["mcp"] } } }
```

| Tool | Runs | Arguments |
| --- | --- | --- |
| `build` | `cx build` | `release`, `profile`, `target`, `locked`, `features`, `all_features`, `no_default_features`, `package`, `all_targets` |
| `check` | `cx check` | as `build` |
| `test` | `cx test` | as `build`, plus `filter`, `exact`, `test`, `no_fail_fast` |
| `run` | `cx run` | as `build`, plus `bin`, `example`, `args` |
| `fmt` | `cx fmt` | `check`, `package` |
| `add` | `cx add` | `name` (`fmt` or `fmt@^11`), `git`, `tag`, `branch`, `rev`, `path`, `system`, `dev`, `optional`, `features`, `package` |
| `remove` | `cx remove` | `name`, `dev` |
| `metadata` | `cx metadata` | `release`, `profile`, `target`, `features`, `all_features`, `package` |
| `tree` | `cx tree` | `invert`, `depth`, `features`, `package` |
| `why` | `cx why` | `name` |
| `why_setting` | `cx why` | one of `define`, `flag`, `toolchain`, `source`; plus `release`, `profile`, `target`, `features`, `package` |
| `info` | `cx info` | `name`, `usage` |
| `search` | `cx search` | `query` |
| `help` | `cx help --format markdown` | `command` (e.g. `["cache", "gc"]`) |

- **How a call runs:** the installed cx runs the command in the directory
  `cx mcp` was started in, with its input closed and colors off. The result
  is its output (stdout and stderr together; very long output keeps its
  end), followed by `[cx exited with code 6 (build-failed)]`. A non-zero
  code marks the result as an error (`isError`), so the agent sees what
  failed without a second call.
- **Read-only tools** (`metadata`, `tree`, `why`, `why_setting`, `info`, `search`, `help`)
  say so (`readOnlyHint`), so clients can allow them without asking.
- **One call at a time.** The protocol's messages are JSON-RPC 2.0, one per
  line (MCP's stdio transport, protocol versions 2024-11-05 to 2025-06-18).
  Other commands, such as `publish`, are deliberately not tools.

## The reference of the installed cx

`cx help --format json` prints every command of the installed cx, with its
description, arguments, options (with their details), their values,
subcommands and the exit codes, as one JSON document; `cx help <command>
--format json` prints one command. `--format markdown` prints the same as
Markdown, small enough to put one command's reference into an agent's
context (the whole of it is the [commands reference](reference/commands.md)):

```console
$ cx help add --format markdown
# cx add

Add a dependency to cx.toml

**Usage:** `cx add [OPTIONS] <NAME[@REQ]>`
...
```

Both come from the command table that `--help` and the
[completion scripts](installation.md#shell-completions) use, so they always
match the cx that prints them. See
[cx help](reference/commands.md#cx-help) for the JSON fields.

## Agent skills

[Claude Code](https://claude.com/claude-code) skills teach an agent to use
cx well: `cx add` instead of hand-written CMake, `cx.toml` keys, profiles,
reading a resolution failure. They ship inside the cx binary, so they
describe the installed version:

```sh
cx skills list                    # the skills of this cx
cx skills install                 # into the project's .claude/skills/
cx skills install --global        # into ~/.claude/skills/, for every project
cx skills install --skill cx-ci   # just one
```

Run `cx skills install` again after updating cx: it rewrites cx's skills
(`cx-*` directories) and leaves everything else alone. Commit
`.claude/skills/` to give the whole team the same skills. Each skill is a
directory with a `SKILL.md` in plain Markdown, so agents other than
Claude Code can read them too.

## Usage notes

`cx info <package> --usage` prints a package's usage notes for agents: what
to include, what to call, what to avoid. An agent that just ran `cx add`
gets them without finding and reading the whole README:

```console
$ cx info fmt --usage
## Usage

Include `<fmt/format.h>` and call `fmt::format("{}", x)`...
```

A package's notes are, in this order:

1. **The file `package.usage` names**, relative to `cx.toml`. `cx package`
   puts it in the archive.

   ```toml
   [package]
   name = "mylib"
   usage = "AGENTS.md"
   ```

2. **The `## Usage` section of its README** (`README.md` or `README`), up to
   the next heading of the same level. Nothing to set up: a README that has
   one is enough, also for plain CMake packages.

`cx info --usage` downloads the version's archive (or uses the cached one).
Without notes it prints nothing and says so on stderr.

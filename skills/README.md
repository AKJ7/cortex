# Agent skills for cx

[Claude Code](https://claude.com/claude-code) skills that teach an AI
assistant how to use cx well. With them installed, asking "add spdlog to this
project" or "why does this build fail?" in a cx project gets cx-native answers
(`cx add`, `cx.toml`, profiles, ...) instead of hand-written CMake.

| Skill | Helps with |
| --- | --- |
| [cx-project](cx-project/SKILL.md) | creating packages, the layout, `cx.toml`, targets, features, profiles, toolchains, workspaces |
| [cx-dependencies](cx-dependencies/SKILL.md) | adding and updating dependencies, `cx.lock`, resolution failures, registries, vendoring, offline builds |
| [cx-migrate-cmake](cx-migrate-cmake/SKILL.md) | turning an existing CMake project into a cx package |
| [cx-publishing](cx-publishing/SKILL.md) | `cx package`/`publish`/`yank`, static and API registries, index signing |
| [cx-ci](cx-ci/SKILL.md) | CI pipelines: locked builds, sanitizers, format and lint checks, caching, audits, JSON output |
| [cx-troubleshooting](cx-troubleshooting/SKILL.md) | diagnosing failing builds, resolutions and tests |

## Installing

Copy the skill directories where Claude Code looks for skills:

```sh
# for every project on this machine
mkdir -p ~/.claude/skills && cp -r skills/cx-* ~/.claude/skills/

# or only for one project (commit them so the whole team gets them)
mkdir -p .claude/skills && cp -r /path/to/cortex/skills/cx-* .claude/skills/
```

Claude Code picks them up in the next session and uses one when a request
matches its description. Each skill is a directory with a `SKILL.md` (and
sometimes a `references/` folder it reads on demand), so other agents that
read Markdown instructions can use them too.

The skills describe the cx of this repository. When cx changes, update the
skill that covers it (the book in `docs/src/` is the source of truth).

# Continuous integration {#ci}

A cx job needs little: cx finds or downloads CMake, Ninja and the LLVM tools
itself, so a runner only needs a C/C++ compiler and git. What's worth getting
right is the cache, so that registry archives, git repositories and tools
aren't downloaded on every run, and that a locked build with a warm cache
makes no network requests at all.

## GitHub Actions: setup-cx

```yaml
name: ci
on: [push, pull_request]
jobs:
  test:
    runs-on: ubuntu-24.04
    steps:
      - uses: actions/checkout@v4
      - uses: AKJ7/cortex/setup-cx@v1
      - run: cx build --locked --all-targets
      - run: cx test --locked --no-fail-fast
```

The action:

- **Installs cx:** the release for the runner (Linux, macOS or Windows, x86-64
  or Arm64), checked against the SHA-256 in the release's `cx-release.toml`
  and in `SHA256SUMS`, and with `release-keys` against the signature
  `cx-release.toml.sig`. If cx.toml sets
  [`cx-version`](reference/manifest.md#minimum-cx-version), the installed cx
  must be at least that version. cx's directory goes on `PATH`, and `CX_HOME`
  is set.
- **Caches** `<CX_HOME>/registry` (archives and index files), `git`, `tools`,
  `patched` and `last-use.toml`, plus `artifacts` and `toolchains` when asked.
  The key is the runner's OS and architecture, cx's version and a hash of
  every `cx.lock` in the repository. A changed `cx.lock` restores the newest
  cache of the same cx (or of any cx) and adds to it.
- **Trims the cache** with `cx cache gc --max-age 30d` right after restoring
  it, so the cache that gets saved only holds what's still used. (An exact hit
  isn't saved again, so it isn't trimmed either.) gc never removes what the
  project's `cx.lock` needs.
- **Annotates** cx's `error:`/`warning:` lines and the compilers' diagnostics
  (GCC, Clang and MSVC) on the pull request.

| Input | Default | Meaning |
| --- | --- | --- |
| `version` | `latest` | an exact cx version such as `1.5.0`, or `latest` |
| `cache` | `true` | cache cx's downloads |
| `artifact-cache` | `false` | also cache compiled dependencies ([`build.artifact-cache`](build-cache.md)) |
| `toolchains` | `false` | also cache [managed compilers](toolchains.md) (large) |
| `gc-max-age` | `30d` | what `cx cache gc --max-age` removes before the cache is saved |
| `working-directory` | `.` | the project's directory, for `cx-version` and `cx cache gc` |
| `problem-matcher` | `true` | annotate diagnostics |
| `release-keys` | none | `ed25519:<base64>` keys (comma-separated) the release must be signed with; needs OpenSSL 3 on the runner |
| `releases` | GitHub's | where releases are, for a mirror with the same layout |

| Output | Meaning |
| --- | --- |
| `cx-version` | the installed version |
| `cache-hit` | `true` when the cache key matched exactly |
| `cx-home` | the cache directory (`CX_HOME`) |

**Offline builds:** with `cache-hit` and `--locked`, `cx build --locked
--offline` must work: nothing on the build path needs the network once
everything is locked and cached. Cache `target/` only per compiler and
profile, if at all; cx's own cache is what saves downloads.

**Downloading first:** [`cx fetch`](reference/commands.md#cx-fetch) downloads
and checks everything `cx.lock` names, for every platform, and builds nothing;
`--tools` adds the managed compiler, CMake and Ninja. `cx build --offline`
then needs no network. It only reads `cx.toml` files, `cx.lock` and `[patch]`
files, so in a container image the downloads get a layer of their own, which
only changes with the dependencies:

```dockerfile
COPY cx.toml cx.lock ./
RUN cx fetch --tools --locked
COPY . .
RUN cx build --release --offline
```

(In a workspace, copy the members' `cx.toml` files too.)
[`examples/38-fetch-offline`](https://github.com/AKJ7/cortex/tree/master/examples/38-fetch-offline)
is such a project.

**Compiler caches:** `build.compiler-cache = "auto"` (the default) uses
sccache or ccache when the runner has one; set them up with their own
actions.

**Warnings as errors:** set `CX_DENY_WARNINGS=1` in the job's `env` (or pass
`--deny-warnings`) so that CI fails on a warning while local builds only show
it. Only the package's own code is affected, never its dependencies; see
[Warnings and lints](profiles.md#warnings-and-lints).

**Releases:** `cx dist` writes the archives, checksums and install scripts
of your programs into `target/dist/` ([Distributing programs](distributing.md));
run it per runner (`--target`), collect the archives in one job, and run
`cx dist --manifest-only` there before uploading `target/dist/*` to the
release. To publish to a `cx-registry` without a stored token, give the job
`permissions: id-token: write` and let the registry trust the workflow
([trusted publishing](publishing.md#trusted-publishing-from-ci)).

## Other CI systems

The same steps, by hand. Install cx with the install script (it checks the
archive's SHA-256), cache `CX_HOME` keyed on `cx.lock`, and trim it with
`cx cache gc` before it's saved.

### GitLab CI

```yaml
test:
  image: gcc:14
  variables:
    CX_HOME: "$CI_PROJECT_DIR/.cx-cache"
  cache:
    key:
      files: [cx.lock]
    paths: [.cx-cache/registry, .cx-cache/git, .cx-cache/tools, .cx-cache/patched, .cx-cache/last-use.toml]
  before_script:
    - curl -LsSf https://github.com/AKJ7/cortex/releases/latest/download/install.sh | sh
    - export PATH="$HOME/.local/bin:$PATH"
  script:
    - cx build --locked --all-targets
    - cx test --locked --no-fail-fast --junit target/junit.xml
    - cx cache gc --max-age 30d
  artifacts:
    reports:
      junit: target/junit.xml
```

### Azure Pipelines

```yaml
pool:
  vmImage: ubuntu-24.04
variables:
  CX_HOME: $(Pipeline.Workspace)/.cx-cache
steps:
  - task: Cache@2
    inputs:
      key: 'cx | "$(Agent.OS)" | **/cx.lock'
      restoreKeys: 'cx | "$(Agent.OS)"'
      path: $(CX_HOME)
  - script: |
      curl -LsSf https://github.com/AKJ7/cortex/releases/latest/download/install.sh | sh
      echo "##vso[task.prependpath]$HOME/.local/bin"
    displayName: Install cx
  - script: cx build --locked --all-targets && cx test --locked --no-fail-fast
  - script: cx cache gc --max-age 30d
    displayName: Trim the cx cache
```

## Where the time goes

`cx build --timings` writes a report of the build's phases, each package's
compile time and how busy the jobs were; `--timings=trace` adds the headers
and templates that cost the most (Clang). Upload `target/cx-timings/` as a
build artifact to look at it. See [Build timings](output.md#build-timings).

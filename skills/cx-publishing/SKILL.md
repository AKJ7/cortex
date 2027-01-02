---
name: cx-publishing
description: Package and publish cx (cx.toml) C/C++ libraries to a registry, host a static or API registry, sign registry indexes, yank versions, and manage registry tokens. Use this whenever the user wants to release or share a cx package, run `cx package` or `cx publish`, set up a company or private package registry for C/C++, publish into a git-hosted index, sign an index with Ed25519, yank a bad release, or fix errors like "already in the registry", "needs a description and a license" or "is a path dependency".
---

# Publishing cx packages

A registry is an index of TOML files (one per package, listing every version)
plus `.tar.gz` archives with SHA-256 checksums. cx can write to it directly
(static registry: a directory you push with git/rsync/CI) or upload to a
server (API registry).

## Before publishing: what a registry requires

- `description` and `license` in `[package]`.
- Only registry dependencies, all from the same registry. A `path` or `git`
  dependency must be published first and replaced with `name = "^x.y"`.
  Dev-dependencies don't matter (they're not published).
- A new `package.version`: published versions can never be replaced. Bump it
  (semver: breaking changes → major). `cx package`/`cx publish` check this:
  with Clang installed they compare the public headers (`include/`) with the
  newest older version in the registry and refuse a bump that's too small
  (`has breaking changes for a patch release`; `--no-semver-check` skips it).
  `cx semver-check` shows the changes on their own (`--baseline 1.4.0`).
  Class templates' public members count too. Every header must compile on its
  own (dev-dependencies are available), else publishing fails; leave one out
  with `[package.metadata.cx] semver-check-exclude = ["include/x/win32.hpp"]`.
- Usage notes for coding agents: a `## Usage` section in the README, or
  `usage = "AGENTS.md"` in `[package]` (packaged; `cx info <name> --usage`
  prints it).
- `cx-version = "1.2"` in `[package]`: the oldest cx that can build it. Older
  cx versions then pick an older version of the package instead of failing on
  it. Without it, `cx publish` fills in the index entry's from the newest key
  the manifest uses, with a warning.

## The workflow

```console
$ cx package --list          # which files go in (cx.toml, include/, src/, tests/, examples/, benches/, fuzz/, LICENSE*, README*)
$ cx semver-check            # API changes since the last published version, and whether the bump allows them
$ cx package                 # target/package/<name>-<version>.tar.gz, then builds the unpacked copy
$ cx publish --dry-run       # all checks, no upload (without a registry: against the public index)
$ cx publish                 # to the default registry (or --registry NAME)
$ cx publish --workspace     # every member, in dependency order (or -p A -p B)
```

- **Workspaces:** members to be published depend on each other by version
  (`core = "^1.2"`, still the member inside the workspace), never by `path`.
  cx packages and builds all of them before the first upload and skips versions
  the registry has, so a rerun continues an interrupted release. Keep a member
  out with `publish = false` in its `[package]`.

- Adjust files with `[package] include = ["data/**"]` / `exclude = [...]`.
  Generator inputs, `build.c`/`build.cpp` and `build.cmake` are included
  automatically (a build script needs `cx-version = "1.5"` or newer).
- The verification build catches headers or sources that only existed in the
  working tree; fix those rather than reaching for `--no-verify`.
- Archives are reproducible (sorted, zeroed timestamps and owners): the same
  sources always give the same checksum.

## Static registries

```console
$ mkdir my-index && echo 'dl = "archives/{name}-{version}.tar.gz"' > my-index/config.toml
$ cx publish --index ./my-index            # appends the [[version]] block and copies the archive
$ cd my-index && git add -A && git commit -m "mylib 1.2.0" && git push
```

Consumers point at it with `[registries] default = "https://.../my-index"` (any
static web host works: GitHub Pages, S3, nginx), `file:///path`, or a plain
directory. When the configured registry itself is a directory, `--index` isn't
needed.

`cx publish --index` and `cx yank --index` also update `search.toml`, which
`cx search` reads; for an index edited by hand, `cx index search ./my-index`
writes it. Commit it with the index files.

Libraries that aren't published to the registry can still be listed from their
upstream release archives (a seed index): an entry with `build = "cmake"`,
`url = "<upstream .tar.gz or .zip>"`, its `checksum`, `strip-prefix`
(the archive's top directory), `targets` and `options`. Files cx should lay
over the sources (a `cx.toml`, which makes it `build = "cx"`, or a fixed
`CMakeLists.txt`) go under `overlays/<name>/<version>/` and are listed with
their checksums in `[version.overlay]`.

Don't write such entries by hand; these commands maintain a seed index:

- `cx index init ./my-index` starts its git repository, with GitHub workflows that check pull requests, propose
  upstream's releases every night, and publish the signed index on GitHub Pages (secret `CX_INDEX_KEY`).
- `cx index import vcpkg <vcpkg>/ports <port>... --index ./my-index` (or `conan
  <conan-center-index>/recipes <recipe>...`) drafts entries and prints what it couldn't translate: read those
  notes and fix the entry. `--with-dependencies` also imports what the index lacks for it.
- `cx index overlay <pkg> --header-only | --sources '<glob>' [--include <dir>] | --subdirectory <dir>` writes the
  CMakeLists.txt of a library without one; without a shape it updates the checksums after an edit, or proposes a shape.
- `cx index lint --index ./my-index` finds what is missing or wrong in entries without building them.
- `cx index revise <pkg>@<version> --index ./my-index` copies a published entry as its next `revision`; make a
  repair (options, targets, overlay) there, never in the published entry. `cx.lock` keeps the old one until `cx update`.
- `cx index archives --index ./my-index` finds upstream archives that changed or are gone.
- `cx index check <pkg>... --index ./my-index` builds versions as a user would; in CI, `--changed-since origin/main`
  instead of names takes what the branch changes. "Undefined symbols" means that the overlay misses a source file
  (or the entry needs `link-all = false # why`). `--jobs N` with logs in `target/index-check/`, `--resume` to skip what
  passed, and `--isolated` (Podman or Docker, Linux) to find dependencies that only your machine has.
- `cx index bump <pkg>... --index ./my-index` adds upstream's newest release, checked; `--all` for every package.
- `cx index site ./my-index ./public` writes a website for it; `--outside <DIR>` adds the libraries of Conan,
  vcpkg and xmake checkouts to its search.

`cx help index import` (and the others) has their options.

## API registries

`config.toml` of the index gains `api = "https://registry.example.com/api"`.
`cx publish` then sends `PUT <api>/v1/packages/<name>/<version>` with the index
entry and the archive (each length-prefixed) and the token as
`Authorization: Bearer`. Store tokens with `echo "$TOKEN" | cx login
--registry NAME`, or set `CX_TOKEN` / `CX_TOKEN_<NAME>` in CI. Tokens are only
sent to the registry's own host and never printed. To keep tokens out of
files, set `[registries.NAME] credential-provider = "cx:keychain"` (or
`["cx:token-from-stdout", "op", "read", "..."]`) in `~/.config/cx/config.toml`.
From GitHub Actions, prefer trusted publishing to a stored token: the server
operator runs `cx-registry trust add <ROOT> <PACKAGE> --github OWNER/REPO
--workflow release.yml [--environment NAME] --audience <api host>`, and the
job gets `permissions: id-token: write`; `cx publish` then trades the job's
identity for a 15-minute token (no `CX_TOKEN` set). Refused exchanges fall
back to the credential providers, with a note saying why.

To run a private API registry, use `cx-registry` (installed next to cx):
`cx-registry init DIR`, `cx-registry token add DIR --name ci --scope publish`
(prints the token once), `cx-registry serve DIR --listen 0.0.0.0:8080`
(`--quota MIB` and `--max-uploads-per-hour N` limit each user; `/` is a website
with a page per package, its sources and download counts), behind
an HTTPS reverse proxy. It checks every upload against its cx.toml, and
answers `cx search` (`GET <api>/v1/search`).

For a registry open to the public: `--storage s3://BUCKET[/PREFIX]` (`--s3-endpoint URL`, credentials in the
`AWS_*` variables) keeps the files in an object store; `DIR/.cx-registry/github.toml` (`client-id`,
`min-account-age = "30d"`, `scoped-only = true`) plus `CX_GITHUB_CLIENT_SECRET` lets people sign in with GitHub at
`/account` to make tokens and claim scopes; and `cx index check --pending --every 5m` with a token of scope
`check` builds what is published and records the results. That worker runs strangers' build scripts: only in an
isolated machine or container.

Package owners, so publishers decide who else may publish:
`cx-registry user add DIR alice` (prints alice's token), `cx-registry team add
DIR infra --member alice`. A user's first publish makes them the owner; then
`cx owner list|add|remove <pkg> [user | team:infra]`. Owners can't remove the
last owner; the administrator uses `cx-registry owner add|remove DIR <pkg>
<owner>`, also for packages published before owners existed. Tokens without
a user keep working as before. `DIR/.cx-registry/log.toml` records every
publish, yank and owner change.

Scoped packages: `name = "acme/zlib"` belongs to the scope `acme`. The
administrator creates it (`cx-registry scope add DIR acme --owner team:infra`;
also `scope list`, `scope remove`); only the scope's owners publish into it.
`cx`, `std` and `cortex` are reserved. A token without a user needs the package
glob `acme/*`.

## Yanking

```console
$ cx yank mylib@1.2.0 [--index ./my-index]     # new resolutions skip it; existing cx.lock files keep working
$ cx yank mylib@1.2.0 --undo
```

Yank instead of deleting: deleting an archive breaks everyone who locked it.

## Signing a static index

```console
$ cx index keygen --out index.key              # prints the public key; keep index.key secret (mode 0600)
$ cx index sign --key index.key ./my-index     # writes <file>.sig for every index file, and files.toml
$ cx publish --index ./my-index --sign-key index.key
$ cx yank mylib@1.0.0 --index ./my-index --sign-key index.key
```

Consumers who trust it:

```toml
[registries.default]
index = "https://example.com/my-index"
keys = ["ed25519:..."]          # the output of keygen / `cx index pubkey --key index.key`
```

`files.toml` is the signed list of all files, so an old copy of one is refused. If a schedule signs the index,
add `--valid-for 14d`: cx then refuses it once it wasn't signed for that long (what `cx.lock` has still builds).
Consumers can insist on the list with `signed-list = true`.

With keys configured, any unsigned or tampered index file is an error. To
rotate, add the next key to the index's `config.toml` (`keys = [...]`), sign
with the old key, and switch later.

## Installing instead of publishing

For tools, `cx install` (current package, `--git`, `--path` or `name@^1` from a
registry) puts binaries in `~/.local/bin`; `--lib` also installs the library
with a CMake config so plain CMake projects can `find_package()` it.

To ship programs as prebuilt archives instead, add `[dist]` (`include`,
`installers = ["shell", "powershell"]` with `url`, `sbom`, `targets`) and run
`cx dist`: archives, `dist-manifest.toml`, `SHA256SUMS` and install scripts
land in `target/dist/`. `cx publish --binaries target/dist` also puts them
into the registry (`[[version.binary]]`), so `cx install NAME` and `cx x NAME`
download them instead of compiling (`--build` forces a source build).

## Common errors

| Error | Fix |
| --- | --- |
| `needs a description and a license` | add both to `[package]` |
| `is a path dependency` / `git dependency` | publish that dependency first, then depend on its version |
| `depends on the member ... by path` | write the version requirement the message gives; it still builds the member |
| `comes from the registry at ..., but the package is published to ...` | all dependencies must come from the target registry |
| `already in the registry` | bump `package.version` |
| `HTTP 401` / `403` | `cx login --registry NAME` or set `CX_TOKEN_<NAME>` |
| `does not build on its own` | a file is missing from the archive: `package.include`, or move it under `src/`/`include/` |
| `is static (its config.toml has no api)` | publish into a checkout with `--index <dir>` |
| `has breaking changes for a patch release` / `adds to the API` | bump the major (or minor) version as the help line says, or restore the declarations |
| `the API was not compared` (warning) | install Clang, or make the public headers compile on their own |

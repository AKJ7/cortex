# Security {#security-guide}

What cx protects against, and how.

| Threat | Protection |
| --- | --- |
| A corrupted or tampered archive | its `sha256:` checksum in the index, checked on every unpack |
| An archive made to fill the disk or write elsewhere | [limits and path checks](#hostile-archives) while unpacking |
| A compromised network path | TLS with certificate verification, always |
| A compromised index | [signed index files](#signed-indexes), when the registry signs them |
| An old copy of the index, which hides a fix or a yanked version | [the signed list of its files](#old-copies) |
| Dependency confusion | [one name, one registry](#dependency-confusion) |
| Known vulnerabilities | [`cx audit`](#auditing) |
| A registry or tag that changed after locking | [`cx verify`](#verifying-the-lockfile), and `cx.lock` itself |
| A tampered cx release | [checksums, signatures and a test run](#cx-releases) before `cx self update` replaces anything |

## Signed indexes

A registry can sign each of its index files with an Ed25519 key. The
signature is a sibling file, `<file>.sig`, holding a line
`ed25519:<base64 signature>`. Clients that list the registry's public key
check every index file before reading it, including copies from the cache:

```toml
# .cx/config.toml
[registries.default]
index = "https://registry.example.com/index"
keys = ["ed25519:…"]   # printed by `cx index keygen`
```

- **With keys configured,** a missing or invalid signature is an error, never
  a warning.
- **Without keys,** signatures are ignored, as before.
- **Archives** don't need signatures of their own: the signed index holds
  their checksums.
- **Key rotation:** the index's `config.toml` may list more keys,
  `keys = ["ed25519:…"]`. They're trusted once `config.toml` itself verifies
  with a configured key. Index files can carry several signatures (one per
  line) while keys change.

Signatures use Ed25519 (RFC 8032), through
[Monocypher](https://monocypher.org).

### Old copies

A signature says who wrote a file, not that it is the current one. Whoever controls the server or the way to it
could serve last month's files, signatures included, and so hide that a version was yanked. That is what
`files.toml` is for, which `cx index sign` writes and `cx-registry` keeps current: the signed list of every
index file with its checksum, and when it was made.

- **Every file must be the listed one.** An older copy, another signed file in its place and a file that is
  missing are errors. A file the list doesn't name doesn't exist for cx.
- **The list never goes back.** cx remembers the newest one it accepted from each registry. When a server or
  mirror sends an older one, cx warns and goes on with the newer. A list from the future is refused.
- **It can expire.** With `cx index sign --valid-for 14d`, cx refuses the index once it wasn't signed again for
  14 days. Without it, a computer that has never seen the registry can't tell that everything there is old.
  Pick a time that a schedule renews well before it ends; `cx-registry` uses 14 days and renews every day.
- **What `cx.lock` has still builds** when the list has expired, also on a new computer: the lockfile says
  which version and archive it is.

A signed registry without a `files.toml` still works, unless cx has seen one there before. To refuse it from the
first time on, which matters for CI machines that start empty:

```toml
[registries.default]
index = "https://registry.example.com/index"
keys = ["ed25519:…"]
signed-list = true
```

[The public index](registries.md#the-public-index) must always have one.

### Signing a static registry

```console
$ cx index keygen --out index.key      # prints the public key for `keys`
ed25519:3d4017c3e843895a…
$ cx index sign --key index.key ./my-index      # --valid-for 14d if a schedule signs it again
      Signed 42 index files in `./my-index`
$ cx publish --index ./my-index --sign-key index.key
$ cx yank mylib@1.0.0 --index ./my-index --sign-key index.key
$ cx index pubkey --key index.key      # print the public key again
```

`index.key` holds the secret key (mode `0600`); keep it out of the index's
repository. `cx index sign` signs `config.toml`, every package file and the
list of them, and can be run again at any time. `--sign-key` re-signs only the
files that `publish` or `yank` changed, and the list. An API registry signs on
the server.

## Dependency confusion

With several registries, a public package must never stand in for a private
one with the same name. cx guarantees that:

- **One name, one registry:** a dependency is looked up only in the registry
  its declaration names (`registry = "internal"`, or the default one), never
  in another registry as a fallback.
- **One name, one source:** all declarations of a name must agree on the
  source, unless the root's `cx.toml` overrides it with a `git` or `path`
  dependency, or a Conan or xmake one with an exact version.
- **The lockfile records it:** each `cx.lock` entry has its full source
  (`registry+<url>`). When a package's source changes, the change is shown
  when `cx.lock` is updated, and with `--locked` it's an error:

```
error: `mathx` is locked from `registry+https://cx.corp.example/index`, but `app` now takes it
from `registry+https://registry.example.com/index`; with --locked, cx won't switch a package's
source. If the change is intended, run without --locked to update cx.lock
```

## Hostile archives

A checksum says that an archive is the published one, not that it is harmless.
cx unpacks packages, prebuilt binaries and shared artifacts with its own
readers, which refuse:

- **paths that leave the destination:** absolute ones, `..`, and names with a
  NUL byte;
- **links that leave it:** a link's target must stay inside, and no link may be
  made through another link or go up again after one;
- **archives past a limit.** The error names the limit and its
  [setting](configuration.md#settings):

| Setting | Limit | Default |
| --- | --- | --- |
| `archive.max-size` | what one archive unpacks to, copies for hard links included | 4 GiB |
| `archive.max-entries` | files, directories and links | 500000 |
| `archive.max-ratio` | unpacked size as a multiple of the archive's; not checked below 64 MiB | 250 |
| `archive.max-path` | bytes in one path | 4096 |

```console
$ cx config set archive.max-size 8GiB
```

Compilers and tools that cx downloads itself have no such limits: their
checksums are built into cx. TOML files, SPDX expressions and `cfg(...)`
conditions may be nested 128 levels deep, and JSON 256. `cx-registry` limits
requests with `--max-upload`, and an upload may unpack to at most 16 times
that.

cx's own readers are fuzzed in CI, on every change and for longer every night
(`fuzz/` in the repository).

## Auditing

`cx audit` checks every package in `cx.lock` against an advisory database:

```console
$ cx audit
vulnerability: mathx v1.1.0: CX-2026-0001: Integer overflow in mathx::add
  affected: >=1.0.0, <1.2.0; patched: >=1.2.0
  https://example.com/advisories/CX-2026-0001
     Scanned 14 locked packages against 87 advisories
error: cx.lock has 1 vulnerability and 0 warnings
$ cx audit --deny warnings     # for CI: unmaintained packages fail too
```

- **The database:** a git repository (fetched and cached like a git
  dependency, and usable with `--offline` once fetched) or a directory of
  TOML files. Set it with `--db`, `audit.database` in the
  [configuration](configuration.md), or `CX_AUDIT_DB`.
- **Exit status:** non-zero for any vulnerability, and for warnings with
  `--deny warnings`.
- **Resolution isn't changed:** cx reports advisories but never avoids
  versions because of them.

Each advisory is one TOML file anywhere in the database:

```toml
[advisory]
id = "CX-2026-0001"
package = "mathx"
title = "Integer overflow in mathx::add"
url = "https://example.com/advisories/CX-2026-0001"   # optional
informational = "unmaintained"                         # optional: a warning, not a vulnerability
withdrawn = "2026-03-01"                               # optional: the advisory no longer applies

[versions]
affected = [">=1.0.0, <1.2.0"]   # requirements, as in cx.toml; any of them matches
patched = [">=1.2.0"]            # optional, shown in the report
```

The public database is [cx-advisories](https://github.com/AKJ7/cx-advisories). It isn't
used unless you name it: `cx audit --db https://github.com/AKJ7/cx-advisories`.

## Dependency policy

Rules that have nothing to do with vulnerabilities (only permissive licenses,
nothing from git, nothing from outside the company registry, never a
particular package) go into `[policy]` in the root `cx.toml` (the workspace
root's in a workspace; members' are ignored), and `cx audit` checks them
(the repository's
[`examples/23-policy-and-reproducible`](https://github.com/AKJ7/cortex/tree/master/examples/23-policy-and-reproducible)
has a policy with an exception, and a reproducible release build):

```toml
[policy]
licenses = ["MIT", "Apache-2.0", "BSD-2-Clause", "BSD-3-Clause", "BSL-1.0", "Zlib"]
unlicensed = "deny"          # packages without a license: deny | warn | allow (default warn)
sources = ["registry+https://index.example.com", "git+https://github.com/acme/*"]
deny = ["openssl@<3", "leftpad"]

[[policy.exception]]
package = "readline"
license = "GPL-3.0-or-later"
reason = "only used by the dev REPL example"
```

```console
$ cx audit                   # advisories (if a database is configured) and the policy
$ cx audit --policy-only     # only the policy
denied: readline v8.2.0 (dev-dependency): is licensed `GPL-3.0-or-later`, and `policy.licenses` doesn't allow `GPL-3.0-or-later`
    app v0.1.0 (/home/me/app)
    └── readline v8.2.0 (readline = "^8", [dev-dependencies] of app)
  if it's intended, add to cx.toml:
    [[policy.exception]]
    package = "readline"
    license = "GPL-3.0-or-later"
    reason = "..."
     Checked 23 packages against [policy]
error: cx.lock has 1 policy violation
```

- **Licenses** are SPDX expressions, from the same places `cx sbom` reads:
  the `license` key on the dependency in `cx.toml`, the package's own
  `cx.toml`, or its index entry. `MIT OR Apache-2.0` passes if either is
  allowed, `MIT AND Zlib` only if both are. `+` and `WITH` are part of the
  license: `GPL-2.0-only WITH Classpath-exception-2.0` needs that whole text
  in `licenses`. Identifiers are compared case-insensitively; an invalid
  expression is a violation. Without `licenses`, licenses aren't checked,
  but `unlicensed` still applies.
- **Sources** are globs (`*` within one `/`-separated part, `**` across
  them) over the `cx.lock` source ids: `registry+<url>`,
  `git+<url>?tag=...`, `path+<path>`. Path packages inside the workspace
  always pass, and system and vcpkg packages have no source to check.
- **`deny`** takes package names, optionally with a version requirement
  (`openssl@<3`); a requirement never matches a system package, whose version
  cx doesn't know. Exceptions don't apply to denied packages.
- **Dev- and build-dependencies** are checked too, and labeled;
  `dev = false` skips them. Every platform's dependencies and every feature's
  optional ones are checked, since `cx.lock` holds them all.
- **Exceptions** name a `package`, a `reason`, and what they allow: a
  `license` expression (compared after normalizing), a `source` glob, or,
  with neither, any license and source. An exception that allows nothing gets
  a warning, so stale ones don't pile up.
- **Exit status:** non-zero for any denied item; `unlicensed = "warn"`
  only warns. Workspace members themselves aren't checked.
- **No changes:** like advisories, the policy never changes resolution or
  `cx.lock`. It reads the resolution `cx.lock` describes, so a stale
  `cx.lock` is an error (run `cx lock` first).

## Software bill of materials

`cx sbom` writes an SBOM of what the package's build uses, from `cx.lock`
and the manifests:

```console
$ cx sbom                                     # CycloneDX 1.6 JSON on stdout
$ cx sbom --format spdx --output app.spdx.json
$ cx sbom --target aarch64-unknown-linux-gnu  # only what that platform builds
$ cx sbom --include-dev                       # dev- and build-dependencies too, marked
$ cx sbom --with-vulnerabilities              # cx audit's findings (CycloneDX only)
```

- **Each component** has its name, version, license (the SPDX expression from
  its `cx.toml` or index entry), a package URL, the checksum of a registry
  archive, the commit of a git package, and its dependencies.
- **Package URLs:** `pkg:github/<owner>/<repo>@<commit>` for GitHub sources;
  otherwise `pkg:generic/<name>@<version>` with a `checksum` and
  `repository_url` (registry), or `vcs_url` (git) qualifier. (`pkg:cx` is not
  a registered purl type yet.)
- **System and vcpkg packages** are listed without version or hash, marked
  as provided by the environment: cx can't know which copy `find_package()`
  will find.
- **Missing licenses** are `NOASSERTION`, with a warning that says where to
  add one: `license = "..."` on the dependency in `cx.toml` (for plain CMake
  sources), or in the index entry.
- **Deterministic:** components are sorted, the serial number is derived from
  `cx.lock`, and there is no timestamp unless `SOURCE_DATE_EPOCH` is set
  (SPDX requires one, so it says 1970-01-01 then). The same lockfile gives
  the same SBOM.

## Verifying the lockfile

`cx verify` checks that what `cx.lock` pins is still what the sources serve:

- **Registry packages:** the index still lists the locked version with the
  locked checksum, and the archive, downloaded again without using the
  cache, matches it.
- **Git packages:** the locked commit still exists in the repository, and a
  locked tag still points at it.

It reports every mismatch and exits non-zero if there are any. Path packages
are skipped.

`cx verify --rebuild` checks the other end: that building the project again,
at another path, gives the same bytes. See
[Reproducible builds](profiles.md#reproducible-builds).

## cx releases

`cx self update` and the install scripts read a release's `cx-release.toml`,
which lists each platform's archive with its SHA-256.

- **Checksums:** an archive that doesn't match is never unpacked.
- **Signatures:** the release workflow signs `cx-release.toml` with the
  project's release key (`cx-release.toml.sig`, the same format as
  [signed indexes](#signed-indexes)). A cx built with release keys
  (`self_update::kReleaseKeys`) refuses releases without a valid signature.
  `CX_SELF_UPDATE_KEYS` replaces the built-in keys, for organizations that
  mirror and re-sign releases. The install scripts check the checksum but
  not the signature, because a shell has no Ed25519 tool.
- **A test run:** the new `cx` must run and report the version the release
  claims before it replaces the old one. Until then, nothing is changed.
- **Provenance:** every archive has a GitHub build attestation:
  `gh attestation verify cx-<version>-<platform>.tar.gz --repo AKJ7/cortex`.

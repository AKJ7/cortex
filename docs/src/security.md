# Security {#security-guide}

What cx protects against, and how.

| Threat | Protection |
| --- | --- |
| A corrupted or tampered archive | its `sha256:` checksum in the index, checked on every unpack |
| A compromised network path | TLS with certificate verification, always |
| A compromised index | [signed index files](#signed-indexes), when the registry signs them |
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

### Signing a static registry

```console
$ cx index keygen --out index.key      # prints the public key for `keys`
ed25519:3d4017c3e843895a…
$ cx index sign --key index.key ./my-index
      Signed 42 index files in `./my-index`
$ cx publish --index ./my-index --sign-key index.key
$ cx yank mylib@1.0.0 --index ./my-index --sign-key index.key
$ cx index pubkey --key index.key      # print the public key again
```

`index.key` holds the secret key (mode `0600`); keep it out of the index's
repository. `cx index sign` signs `config.toml` and every package file, and
can be run again at any time. `--sign-key` re-signs only the file that
`publish` or `yank` changed. An API registry signs on the server.

## Dependency confusion

With several registries, a public package must never stand in for a private
one with the same name. cx guarantees that:

- **One name, one registry:** a dependency is looked up only in the registry
  its declaration names (`registry = "internal"`, or the default one), never
  in another registry as a fallback.
- **One name, one source:** all declarations of a name must agree on the
  source, unless the root's `cx.toml` overrides it with a `git` or `path`
  dependency.
- **The lockfile records it:** each `cx.lock` entry has its full source
  (`registry+<url>`). When a package's source changes, the change is shown
  when `cx.lock` is updated, and with `--locked` it's an error:

```
error: `mathx` is locked from `registry+https://cx.corp.example/index`, but `app` now takes it
from `registry+https://registry.example.com/index`; with --locked, cx won't switch a package's
source. If the change is intended, run without --locked to update cx.lock
```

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

There is no public advisory database for cx packages yet; the format is
ready for one.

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

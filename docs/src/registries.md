# Registries {#registries}

A registry is an index of published packages and their versions. cx reads
registries over HTTPS, over HTTP, or from a local directory.

## Configuring registries

Registries are named in the [configuration files](configuration.md), so a
project can commit which registries it uses:

```toml
# .cx/config.toml
[registries]
default = "https://registry.example.com/index"
internal = "https://cx.corp.example/index"
```

Environment variables override the files:

```sh
export CX_REGISTRY=https://registry.example.com/index        # the default registry
export CX_REGISTRY_INTERNAL=https://cx.corp.example/index     # a registry named "internal"
```

```toml
[dependencies]
fmt   = "^11"                                          # the default registry
tools = { version = "^2", registry = "internal" }      # the registry named "internal"
```

URLs can be `https://`, `http://`, `file://` or a plain directory path.

A private registry needs a token: store it with `cx login --registry
internal`, or set `CX_TOKEN_INTERNAL`. See
[Credentials](configuration.md#credentials).

## Caching and offline use

- **Caching:** index files and archives are cached in `~/.cache/cx`, or
  `$CX_HOME`. Index files are revalidated with conditional requests (`ETag` /
  `Last-Modified`), at most once per cx run.
- **Locked packages:** packages pinned in `cx.lock` are answered from the
  cache, so a fully locked build needs no network.
- **Unreachable registry:** cx uses the cache and prints a warning.
- **`--offline`, `CX_OFFLINE=1` or `net.offline = true`:** cx never uses the
  network, including git. Anything that isn't cached is an error that tells
  you so.
- **Retries:** a request that fails to connect, or gets a 5xx or 429 answer,
  is retried `net.retries` times (default 2) with a short backoff.
- **Parallel fetching:** index files and archives are fetched in parallel.

## Mirrors

Where direct internet access is blocked, a registry can be downloaded from a
mirror (Artifactory, Nexus, or a static copy made with `cx vendor` or `wget
--mirror`) without changing its identity:

```toml
# ~/.config/cx/config.toml or .cx/config.toml
[registries.default]
index = "https://index.cx.dev"
mirror = "https://artifacts.corp.example/cx/index"
mirror-archives = true                 # archives from the mirror too (the default)
mirror-credential-provider = "cx:keychain"   # only if the mirror needs a token
```

`CX_REGISTRY_MIRROR` (or `CX_REGISTRY_MIRROR_<NAME>` for a named registry)
wins over `mirror` in the files.

- **The identity stays `index`.** `cx.lock` says `registry+https://index.cx.dev`
  with or without the mirror, so a lockfile made inside the company matches one
  made outside, and the index cache is shared between both.
- **What comes from the mirror:** every index file (`config.toml`, package
  files, signatures, `search.toml`, overlays), and with `mirror-archives`
  the archives: a relative `dl` URL is resolved against the mirror, a `dl` URL
  under the index URL moves to the same place under the mirror, and any other
  archive URL (such as the upstream archives of a
  [seed index](#upstream-archives-and-overlays)) is read from
  `<mirror>/archives/<sha256>`, named after its checksum. With
  `mirror-archives = false` only the index comes from the mirror.
- **No fallback to the registry.** If the mirror can't be reached, cx uses
  its cache with a warning, as for any registry, and never quietly goes to
  the registry's own URL.
- **Trust doesn't move:** signature keys still come from your configuration
  (`keys`), so a mirror can't forge index files, and archives are still checked
  against their checksums.
- **Credentials:** the registry's token is only sent to the registry's host.
  The mirror gets a token only from `mirror-credential-provider`, which is
  asked as the registry `<name>-mirror` (e.g. `[registries.default-mirror]` in
  `credentials.toml` for `cx:token`).
- **Publishing** (`cx publish`, `cx yank`) always goes to the registry
  itself.
- `cx config get registries.default` notes the mirror (on stderr), and `cx
  config list` shows both with where each came from. The mirror settings are
  edited in the file, not with `cx config set`.

The repository's
[`examples/19-mirror-and-patch`](https://github.com/AKJ7/cortex/tree/master/examples/19-mirror-and-patch)
reads a registry at an address that doesn't exist from a mirror directory
inside the example, so it builds offline.

## Security

- **Archives:** every archive is checked against the `sha256:` checksum in
  the index before it is unpacked, and checked again whenever a cached copy
  is unpacked.
- **TLS certificates:** always verified. To use a different CA bundle, set
  `SSL_CERT_FILE`.
- **Signed indexes, auditing, dependency confusion:** see
  [Security](security.md).

## Hosting a registry

A registry is just static files, so any web server, GitHub Pages or an
object store can host one:

```
index/
├── config.toml          dl = "archives/{name}-{version}.tar.gz"
├── fm/t/fmt             one file per package (see below for the path)
├── 3/z/zlb
└── archives/
    └── fmt-11.1.4.tar.gz
```

**`config.toml`** sets `dl`, the archive URL template. `{name}` and
`{version}` are filled in. A relative template is resolved against the index
URL. An optional `api` URL makes it an API registry that accepts
`cx publish` over HTTP (see [Publishing](publishing.md#api-registries)).
[`cx-registry`](publishing.md#running-a-registry-cx-registry) serves such a
registry.

**Package files** live at a path derived from the lower-cased name, as on
crates.io:

| Name length | Path |
| --- | --- |
| 1 | `1/<name>` |
| 2 | `2/<name>` |
| 3 | `3/<first letter>/<name>` |
| 4 or more | `<first two>/<next two>/<name>` |
| [scoped](publishing.md#scoped-packages), `<scope>/<name>` | `scopes/<scope>/<name>` |

In file names, a scoped package's `/` is a dot: `{name}` in `dl` becomes
`acme.zlib`, so archives stay in one directory.

Each package file is TOML, with one `[[version]]` table per published version.
Publishing a version ([`cx publish`](publishing.md)) appends a block:

```toml
[[version]]
version = "11.1.4"
description = "A modern formatting library"   # from cx.toml, for cx search and cx info
license = "MIT"
build = "cmake"                 # "cx" if the archive has a cx.toml
checksum = "sha256:…"           # of the archive
targets = ["fmt::fmt"]          # CMake targets to link (plain CMake packages)
yanked = false                  # true: only used when cx.lock already pins it
build-script = false            # true: building it runs [[generate]], build.c/build.cpp or build.cmake
language = "c++"                # with standard: what its cx.toml asks for (cx packages)
standard = 20
interface-standard = 17         # what its public headers need, if older: resolution compares this one
cx-version = "1.2"              # the oldest cx that can build it (cx packages)
published = "2026-11-30T12:00:00Z"   # when it was published (RFC 3339, UTC), for exclude-newer and cooldown
links = "z"                     # the native library it provides, from `[lib] links`
languages = ["cuda"]            # GPU languages of its sources ("cuda", "hip"): it needs that toolkit

[version.dependencies]
some-dep = "^1.0"
optional-dep = { version = "^2", optional = true, features = ["x"], default-features = false }
windows-dep = { version = "^1", target = "cfg(windows)" }   # only on matching platforms
codegen = { version = "^1", build = true }                  # a build-dependency (a tool)

[version.features]              # cx packages only
default = ["std"]
std = []

[[version.binary]]              # a prebuilt archive of its programs (cx publish --binaries), one per platform
platform = "linux-x86_64"       # cx's platform name, or a target triple
url = "binaries/mytool/1.2.0/mytool-1.2.0-linux-x86_64.tar.gz"   # relative to the index, or absolute
checksum = "sha256:…"
bins = ["mytool"]               # its programs
```

**Archives** are `.tar.gz` files with a single top-level directory (for
example `fmt-11.1.4/`). A cx package's archive contains its `cx.toml`.

### Upstream archives and overlays

A registry can also list libraries that were never published to it, straight
from their upstream releases, as a *seed index* of existing libraries does.
Nothing is repackaged: the entry points at the upstream archive, pinned by
its checksum.

```toml
[[version]]
version = "11.1.4"
build = "cmake"
checksum = "sha256:…"           # of the upstream archive
url = "https://github.com/fmtlib/fmt/releases/download/11.1.4/fmt-11.1.4.zip"
strip-prefix = "fmt-11.1.4"
targets = ["fmt::fmt"]
options = { FMT_TEST = "OFF", FMT_DOC = "OFF" }
```

- **`url`** is where the archive is, instead of `config.toml`'s `dl`: an
  absolute URL, or a path relative to the index. Tokens are only ever sent
  to the index's own host, never to an upstream one.
- **Zip archives** work as well as `.tar.gz`.
- **`strip-prefix`** names the archive's top directory, which becomes the
  package's root (`""` when the archive has none). Without it, the archive
  must have exactly one top directory, whatever its name.
- **`options`** are CMake options of a plain CMake package, set before the
  dependent's own `options` (which win). Booleans become `ON`/`OFF`.
- **`[version.overlay]`** lays files over the unpacked sources, for libraries
  whose own CMake can't be used as it is. Each file has its checksum, and is
  served from `overlays/<name>/<version>/<path>` in the index:

  ```toml
  [version.overlay]
  "cx.toml" = "sha256:…"          # makes it a cx package: the entry needs build = "cx"
  "CMakeLists.txt" = "sha256:…"
  ```

  With a `cx.toml` overlay, the package is native: features, standards and
  public/private dependencies work as for any cx package.

Upstream archives and overlays follow the same rules as other archives: they
are checked against their checksums before they're unpacked (cached copies
too), `cx.lock` records the archive's checksum, a locked and cached build
makes no request, and `cx vendor` copies the unpacked sources with their
overlays.

### Search

`cx search` needs a list of a registry's packages, because package files are
found by name. A registry offers one of:

- **`search.toml`** at the root of the index, one entry per package with its
  newest version and description. `cx publish --index`, `cx yank --index`
  and `cx-registry` keep it current; `cx index search <DIR>` writes it from
  the package files (for an index that is maintained by hand or by other
  tools). Like other index files, it is revalidated once per run and, for a
  signed registry, needs its `.sig`.

  ```toml
  [[package]]
  name = "fmt"
  version = "11.1.4"
  description = "A modern formatting library"
  ```

- **`GET <api>/v1/search?q=<text>&limit=<n>`** for an API registry: the
  matches, best first, in the same format. `cx-registry` implements it.

Without either, `cx search` says that the registry doesn't support search.

The index lists dependencies itself, so cx never downloads source code just
to find out what a package depends on.

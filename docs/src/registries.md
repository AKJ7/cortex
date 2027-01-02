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

## The public index

Without a configured default registry, cx uses the public index,
`https://akj7.github.io/cx-index`. It lists upstream libraries under names
without a scope, is signed, and needs no setup: its key is built into cx.

- **To add a package** or a version, open a pull request at
  [cx-index](https://github.com/AKJ7/cx-index).
- **To use another registry** instead, set `registries.default` or `CX_REGISTRY`.
  cx then never asks the public index. A name comes from one registry only (see
  [Dependency confusion](security.md#dependency-confusion)).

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
platforms = ["cfg(unix)"]       # where it is known to build; `cx add` warns elsewhere, resolution ignores it
freestanding = false            # whether it works without a hosted C/C++ library (`package.freestanding`; cx packages)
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
homepage = "https://fmt.dev"    # shown on the index's website
header = "fmt/format.h"         # what `cx index check` includes; only needed when the name doesn't tell
link-all = false                # don't link every object in that check; say why in a comment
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
  served from `overlays/<name>/<version>/<path>` in the index (`<version>~2` for
  [revision](#repairing-a-published-entry) 2):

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

### Repairing a published entry

An entry can turn out to be wrong while upstream's release is fine: a missing option, a wrong target, an
overlay that doesn't build with a new compiler. Changing it in place would change what projects have locked,
so the repair is another entry for the same version, with a `revision`:

```toml
[[version]]
version = "11.1.4"
checksum = "sha256:…"
options = { FMT_TEST = "ON" }
# …

[[version]]
version = "11.1.4"
revision = 2                      # 1 when it is left out
checksum = "sha256:…"
options = { FMT_TEST = "OFF" }
# …
```

- **New resolutions and `cx update`** take the newest revision that isn't yanked.
- **`cx.lock` records the revision** and keeps it. A project gets the repair when it runs `cx update`, which
  prints `fmt v11.1.4 -> v11.1.4 (revision 2)`.
- **Anything in the entry can differ:** options, targets, dependencies, features, overlay, even the archive's
  `url` and `checksum`. The overlay of revision 2 is in `overlays/<name>/<version>~2/`.
- **A cooldown** counts from the revision's own `published`: until it is old enough, the one before it is used.
- **`cx yank`** marks every revision of the version. There is no need to yank the one that was replaced.

`cx index revise fmt@11.1.4` appends the copy and its overlay for you to edit. Requirements can't name a
revision, and `cx publish` has none: the author of a package publishes a new version instead. cx before 1.7
doesn't know revisions, and refuses a `cx.lock` that has a later one.

### Archives that change or disappear

An index holds checksums, not sources. When a project deletes a release, or its host packs the archive
again with other bytes, packages that worked stop building on every new machine. An index can keep copies:

```toml
# config.toml of the index
archive-mirror = "https://files.example.com/cx"
```

cx reads `<archive-mirror>/archives/<sha256>` when an archive's own `url` can't be downloaded or doesn't
match its checksum, and says so in a warning. The copy has to match the checksum too, so the mirror needs
no trust. A mirror that a user configures ([Mirrors](#mirrors)) comes first, and then this one isn't used.

`cx index archives` downloads every version's archive and reports those that changed or are gone. With
`--out <DIR>` it keeps them in this layout, ready to upload. Copying an archive is redistribution, so
check that the packages' licenses allow it.

### Maintaining an index of upstream libraries

An index of upstream libraries is a directory (usually a git repository) of
such entries. `cx index` writes and tests them, so nobody has to copy URLs and
hashes by hand. Run it in the index directory, or name the directory with
`--index <DIR>`:

```console
$ cx index init                                     # start the repository, with its CI
$ cx index import vcpkg ~/src/vcpkg fmt spdlog      # draft entries from vcpkg ports
$ cx index import conan ~/src/conan-center-index zlib --version 1.3.1
$ cx index lint                                     # find what is missing or wrong in the entries
$ cx index overlay lodepng --sources lodepng.cpp    # a CMakeLists.txt for a library without one
$ cx index check fmt spdlog@1.15.0                  # build them the way users will
$ cx index bump fmt                                 # add upstream's newest release
$ cx index revise fmt@11.1.4                        # repair a published entry in a copy of it
$ cx index sign --key index.key                     # then sign the changed files
```

**`cx index init [DIR]`** writes `config.toml`, a README, `CODEOWNERS`, a `.gitattributes` and GitHub
workflows for the index's repository. An index that is older needs the line `* -text` in its
`.gitattributes`: on Windows, git otherwise changes the line endings of overlay files, and they no longer match
their checksums. The workflows:

- `check.yml` builds what a pull request changes, on Linux (with `--isolated`), macOS and Windows.
- `bump.yml` looks for upstream's releases every night, and opens a pull request
  for each package that has one.
- `publish.yml` signs the index after a push to `main`, with the key in the
  secret `CX_INDEX_KEY`, and publishes it with its website on GitHub Pages. It
  also runs every day, because its signed list is valid for 14 days (see
  [Old copies](security.md#old-copies)).

`search.toml`, the signatures and the website are made when the index is
published, so they aren't in the repository.

**`cx index import`** reads a vcpkg port (`vcpkg.json` and `portfile.cmake`) or
a ConanCenter recipe (`conandata.yml` and `conanfile.py`) without running it:

- The archive is downloaded, checked against the hash the recipe records, and
  its SHA-256 written into the entry. A recipe whose archive is only a
  `.tar.xz` or `.tar.bz2` can't be imported.
- Patches are applied to the sources, exactly or not at all, and the changed
  files become the entry's overlay. So do files that a port copies into the
  sources.
- Dependencies get the version of the port in the same checkout (`^1.3.1`), or
  the recipe's own requirement. Ports that only stand for a library of the
  system (`opengl`) aren't listed.
- What the recipe leaves out, cx looks for in the sources: the `targets` that
  their CMake project declares, the `header` that programs include, and a
  `cmake_minimum_required` that CMake 4 refuses (the entry then gets the option
  `CMAKE_POLICY_VERSION_MINIMUM = "3.5"`). What is clear goes into the entry,
  and the output says so. If several targets or headers fit, a note lists them.
- A license file with the exact words of a common license is suggested in a note,
  for a port that names none. cx never sets it by itself: a file may say that
  only a part of the library is under that license.
- With `--with-dependencies`, the dependencies that the index lacks are imported
  too, each before the packages that need it.
- What depends on a condition, on a feature or on something computed is left
  out and becomes a note: printed, and written above the entry as a `# TODO:`
  comment. Features are never mapped automatically, because a vcpkg feature
  isn't a cx feature. Treat every import as a draft.

**`cx index lint`** reads the entries without building anything. It wants a `description`, an SPDX
`license`, `targets` (for plain CMake packages) and `published` in each, and reports archives of branches,
dependencies the index doesn't have, two spellings of one name (`my-lib` and `my_lib`), overlay files that
don't match their checksum, `link-all = false` without a comment that says why, and `# TODO:` lines. With `--changed-since <REF>` it looks at what the branch
adds or changes, and refuses changes to versions that were published already. Only `yanked`, `platforms`,
`description`, `license`, `homepage`, `header` and `link-all` can change; anything else needs a
[new revision](#repairing-a-published-entry).

**`cx index overlay`** writes a CMakeLists.txt for a library whose sources have none that cx can use, into
`overlays/<name>/<version>/`, with its checksum and target in the entry. It has three shapes:

```console
$ cx index overlay utfcpp --header-only                                  # only headers
$ cx index overlay lz4 --sources 'lib/*.c' --include lib                 # a static library of these sources
$ cx index overlay zstd --subdirectory build/cmake                       # upstream's project isn't at the top
```

`--include` names the directories with headers (default: `include`, else the top), and `--threads` and `--math`
link the system's libraries for them. The sources are listed by name, not as a glob, so a new release can't add
one unseen; `cx index bump` names the files that are new. The file is a start: edit it, then run `cx index overlay
<NAME>` without a shape to bring the checksums up to date. For an entry without an overlay, that prints the command
that fits the sources.

**`cx index check`** makes a small program that depends on exactly this version
and includes one of its headers, and builds it in the `debug` and `release`
profiles (`--profile` for others, `--target` to cross-compile). The archive is
downloaded again, and no cache is used. cx includes the header named after the
package; `header` in the entry, or `--header`, names another one. `--record` writes the result into the
index's `checks.toml`, which the website shows:

```toml
[[check]]
name = "fmt"
version = "11.1.4"
platform = "linux-x86_64"
ok = true
checked = "2026-12-29T10:00:00Z"
```

A static library links even when one of its source files is missing, as long as the program uses nothing from
it. So `cx index check` also links every object of a library whose CMakeLists.txt is in the overlay, and names the
symbols that nothing defines and the files that use them. `--link-all` does it for every package. Some libraries
leave a symbol for their users to define; their entries say so, and why:

```toml
link-all = false # the program defines vApplicationMallocFailedHook()
```

A package with dependencies is also linked into a program that lists the same dependencies itself, as many
projects do.

`--feature-sets` also builds a package that has features without its default ones, and with all of them.
`--all` checks the newest version of every package, and `--shard 2/4` only the second quarter, so that
several machines can share the work.

`--jobs 4` checks four packages at once. Their output goes to `target/index-check/<name>-<version>.log`, and the
terminal shows one line for each. With `--resume`, packages that passed before on this machine are skipped, as long
as nothing that could change the result is different: the entry, its overlay, its dependencies' entries, the
compiler, cx, the profiles and the options. So an interrupted run goes on where it stopped, and after a fix only
what it touches is built again:

```console
$ cx index check --all --jobs 4 --resume
    Skipping 212 packages that passed and haven't changed
    Checking reef v1.0.0 on linux-x86_64
      Passed reef v1.0.0 on linux-x86_64 (4 s)
    Finished 1 passed, 0 failed, 212 skipped
```

What passed is remembered in `<cache>/index-checks/`. `checks.toml` isn't used for this: it is for people, and
doesn't record what a result depended on.

`--isolated` builds in a container, with Podman or Docker, on Linux. The container has compilers, CMake, Ninja and
the programs that builds commonly run, but no libraries, and no network. So it finds what a machine with many
packages installed hides: a dependency that is missing in the entry, and a CMake project that downloads something.
For the latter, cx names the line:

```console
$ cx index check --isolated --all
```

The archives are downloaded before the container starts. The first use builds the image, which takes a few
minutes; its base is pinned by its digest. `--image` uses another image, which needs a C library at least as new as
the one your cx was built with. Like any container, it is no protection against somebody who attacks the kernel.

`--changed-since <REF>` checks what the current branch adds or changes compared
with another branch or commit, instead of the packages you name. Yanked
versions and those whose `platforms` leave this machine out aren't built. It
warns about a published version whose archive changed: projects have its
checksum in their `cx.lock`. A CI checkout needs the whole history
(`fetch-depth: 0`). With `--dependents`, it builds the newest versions of the packages that depend on the
changed ones instead.

**`cx index bump`** looks for a newer release: in the repository's tags when the
archive comes from GitHub or GitLab, else by asking for the next patch, minor
and major versions at the archive's URL. Pre-releases don't count. The new
entry is the newest one with another URL, checksum and `strip-prefix`; overlay
files are copied. When the overlay's CMakeLists.txt lists sources and the release has new ones next to them, a
note names them. `--all` looks at every package with an upstream archive. It is checked before it stays: if it doesn't build, the index
is left as it was (`--no-check` keeps it). `--version` names a release itself.

**`cx index site <DIR> <OUT>`** writes a website of plain files: a page per
package with its versions, license, platforms, dependencies, dependents and
its `cx add` line, plus `index.json` for other tools and an Atom feed
(`feed.xml`) of versions with a `published` time. `--url` is the site's address
for the feed's links, and `--readme` downloads every package's newest version to
show its README, and `--advisories <DIR>` shows what an advisory database (as `cx audit --db` reads it)
says about each. The start page has a wall with a cube for each package (the latest 150 of a larger index);
the search lights up the ones it finds. `--intro` puts what cx is and how to install it there, for an index that
strangers find, and `--repository <URL>` links to the index's repository on GitHub: each package's entry,
and a request for one that is missing. [`cx-registry`](publishing.md#running-a-registry-cx-registry)
serves the same pages for its own packages.

With **`--outside <DIR>`**, the site's search also finds what
[Conan](dependencies.md#conan), [vcpkg](dependencies.md#vcpkg) and [xmake](dependencies.md#xmake) have, in a
section of its own that says nobody checked it, with the line that adds each to a project:

```console
$ git clone --depth 1 https://github.com/conan-io/conan-center-index outside/conan
$ git clone --depth 1 https://github.com/microsoft/vcpkg outside/vcpkg
$ git clone --depth 1 https://github.com/xmake-io/xmake-repo outside/xmake
$ cx index site . public --outside outside
```

Any of the three can be missing. Their recipes are read as text; nothing in them runs. The list is a file of
the website (`outside.json`), not of the index: cx never reads it, so `cx add openssl` can't pick a package
from there by itself. A package of the index that they also have is shown on its page instead, when the
name and the website or repository are the same. `outside/same.toml` names the others:

```toml
[eigen3]
conan = "eigen"
xmake = "eigen"

[args]
vcpkg = false                   # the package named `args` there is another library
```

[`examples/41-library-index`](https://github.com/AKJ7/cortex/tree/master/examples/41-library-index)
goes through these commands with a small library, on your machine only.
[`examples/43-index-drafts`](https://github.com/AKJ7/cortex/tree/master/examples/43-index-drafts)
imports a library and its dependency from ports that say little, and
[`examples/44-index-overlays`](https://github.com/AKJ7/cortex/tree/master/examples/44-index-overlays)
writes overlays for two libraries without a CMake project.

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

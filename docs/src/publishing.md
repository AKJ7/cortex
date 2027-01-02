# Publishing {#publishing}

`cx package` turns a package into an archive. `cx publish` puts that archive
into a [registry](registries.md), and `cx yank` marks a published version so
new resolutions skip it.

```console
$ cx package                          # target/package/mylib-1.2.0.tar.gz, built once to check it
$ cx publish                          # package and publish to the default registry
$ cx publish --registry internal --dry-run
$ cx publish --workspace              # every member, in dependency order
$ cx yank mylib@1.2.0                 # and `cx yank mylib@1.2.0 --undo`
$ cx semver-check                     # compare the API with the last published version
```

## What goes into a package

- **Always:** `cx.toml`.
- **By default:** `include/`, `src/`, `tests/`, `examples/`, `benches/`,
  `fuzz/`, the files of `[[bin]]`, `[[example]]`, `[[bench]]` and `[[fuzz]]`
  paths, the [usage notes](agents.md#usage-notes) file `package.usage`
  names, and top-level `LICENSE*`, `README*` and `COPYING*` files.
- **Never:** `target/`, `.git/`, `.cx/` and `cx.lock`.

Adjust the list with globs in `[package]`. `*` matches within a directory,
`**` across directories, and a plain directory name matches everything in it:

```toml
[package]
include = ["data/**", "scripts/gen.py"]
exclude = ["tests/fixtures/huge"]
```

`cx package --list` prints the files without packaging them.

The archive is a `.tar.gz` with one top-level directory,
`<name>-<version>/`. It's reproducible: entries are sorted, timestamps are
0, and owners are 0, so the same sources always give the same checksum. It is
compressed with cx's own deflate encoder, whose output depends only on the
input (not on a zlib version), about as small as `gzip -6`.

## Verification

`cx package` (and so `cx publish`) unpacks the archive into
`target/package/<name>-<version>/` and builds it there, the way a dependent
would: with its registry dependencies and without dev-dependencies. A
package that only builds because of a file that isn't in the archive fails
here, not on someone else's machine. `--no-verify` skips the build.

## API checks: `cx semver-check`

The solver trusts `^1.2` to mean "compatible", so a version that breaks its
users in a patch release breaks every dependent build. `cx package` and
`cx publish` compare the public API with the newest older version in the
registry, and refuse a version bump that's too small:

```
error: `mylib` 1.4.1 has breaking changes for a patch release
  removed:  `mylib::parse(std::string_view)` (include/mylib/parse.hpp)
  help: publish it as 2.0.0, or restore the declarations
```

```console
$ cx semver-check                     # the changes since the newest older version, and the verdict
$ cx semver-check --baseline 1.4.0    # since this version
$ cx publish --no-semver-check        # skip the check
```

- **What's allowed** depends on the bump: anything for a major one (or a
  `0.x` minor bump, or any `0.0.x` bump), additions for a minor one (or a
  `0.x` patch bump), nothing visible for a patch. Pre-releases allow
  anything.
- **How:** Clang compiles a file that includes every header in `include/`
  into a JSON AST (`-Xclang -ast-dump=json`), once for each version; the
  baseline's archive comes from the registry like a dependency's. Clang is
  the project's compiler if it is Clang, else `clang++` in PATH. Dependencies'
  headers, those of dev-dependencies included, come from the current
  resolution, and cx writes stand-ins for the generated
  `<name>/export.h(pp)`. When a header doesn't compile with the usual include
  directories, cx configures the CMake dependencies once to learn which ones
  their targets really export.
- **C++20 modules:** what the package's module interface units export is
  compared the same way, partitions included, and so are the names of the
  modules. A package can have headers, modules or both. See
  [Modules in the developer tools](modules.md#modules-in-the-developer-tools).
- **What counts:** removed functions, types, variables and enumerators;
  changed parameter or return types; lost default arguments; class layout
  (members added before others, reordered or retyped; new bases; virtual
  functions added or reordered) and enumerator values. Function bodies, macros
  and anything in a `detail` or anonymous namespace are not compared.
- **Class templates** count with their public and protected members, by name
  and signature, and so do their partial specializations:

  ```
  removed:  `mylib::Box<>::get() const` (include/mylib/box.hpp)
  ```

  Renaming a template parameter is no change. Layout, private members,
  `noexcept` and `requires` clauses aren't compared, nor are the members of
  full specializations (`template <> class Box<int>`), which Clang's AST
  doesn't tell apart from instantiations.
- **Lambdas and unnamed types** are compared without their source location, so
  a function that returns a lambda doesn't change when it moves.
- **API and ABI:** layout and enumerator values only change the ABI. That
  only counts for `[lib] kind = "shared"` or `"both"`: a static library is
  rebuilt by its users. For shared libraries, cx also builds both versions
  and runs libabigail's `abidiff` on them when it is installed: removed or
  changed functions and variables (such as one that takes a struct whose
  layout changed) are an ABI break, added ones an addition.
- **When the check can't run** for a reason outside the package (no Clang, no
  registry, offline, a baseline whose headers don't compile), `cx package`
  and `cx publish` warn and go on. `cx semver-check` itself fails then.
- **Headers that don't compile:** when it's this version's headers that don't
  compile on their own, all three fail, since nothing was compared. Fix the
  header, or leave it out (see below).

### Leaving headers out

A header that needs something cx doesn't manage (a platform's SDK, another
compiler) can be left out of the check, by its path from the package's root.
Globs work too:

```toml
[package.metadata.cx]
semver-check-exclude = ["include/mylib/win32.hpp"]
```

It applies to both versions, and always comes from the current `cx.toml`. A
pattern that matches no header is a warning.

## Checking a release first

`cx publish --dry-run` runs every check and uploads nothing: the metadata, the
dependencies' sources, the archive (which it builds), whether the version is new
in the registry, and the API. Without a configured registry it compares with
[the public index](registries.md#the-public-index). If that can't be reached,
the version, the dependencies' registry and the API aren't checked, with a warning.

The public index takes packages by pull request, not from `cx publish`. Fork
[cx-index](https://github.com/AKJ7/cx-index), run `cx publish --index
<CHECKOUT>` in your package, and propose the change.

## Publishing a workspace

`cx publish --workspace` publishes every member of a
[workspace](workspaces.md), and `-p A -p B` the members named. `cx package`
takes the same options.

```console
$ cx publish --workspace --dry-run    # package and check every member, upload nothing
$ cx publish --workspace
$ cx publish -p core -p cli
```

Members that are published must depend on each other by **version**, since a
path means nothing outside the workspace:

```toml
# cli/cx.toml
[dependencies]
core = "^1.2"      # inside the workspace this is still the member `core`
```

- **Order:** a member comes after the members it depends on. A cycle between
  members is an error.
- **Everything is checked first:** cx packages, compares the API of and builds
  every member before it uploads the first one. A member is built against the
  packages just made of the members before it, as if they were already in the
  registry. When one fails, nothing was uploaded.
- **Versions already in the registry** are skipped with a note, so running the
  command again after an interrupted upload goes on where it stopped. Bump the
  versions of the members you want to release.
- **Members that aren't for publishing** say so with `publish = false` in
  `[package]`. `--workspace` skips them, and naming one with `-p` is an error,
  as is publishing a member that depends on one.
- **A member left out:** when `-p` names a member whose dependency is another
  member that the registry doesn't have yet, cx says to publish that one too.

`--binaries` takes one package at a time.

[`examples/42-team-registry`](https://github.com/AKJ7/cortex/tree/master/examples/42-team-registry)
publishes a workspace to a registry on your machine.

## What a registry requires

`cx publish` refuses a package that:

- **lacks metadata:** `description` and `license` must be set in
  `[package]`.
- **has git or path dependencies:** a registry package can only depend on
  registry packages from the same registry. Publish the dependency first.
  (Dev-dependencies are not part of the published dependencies, so they can
  be anything.)
- **is already published:** versions can't be replaced. Bump
  `package.version`.

System dependencies are fine. They aren't listed in the index; cx reads them
from the package's `cx.toml`.

## Static registries

A static registry is a directory of files (see
[Hosting a registry](registries.md#hosting-a-registry)), served by any web
server or used straight from disk. `cx publish` writes into a local copy of
it:

```console
$ cx publish --index ~/src/my-index      # a checkout of the registry's files
$ cd ~/src/my-index && git commit -am "mylib 1.2.0" && git push
```

- **The archive** is copied to where the index's `dl` template points.
- **The index file** gets the new `[[version]]` block appended. Index files
  only ever grow.
- **`search.toml`** gets the package's newest version and description, for
  [`cx search`](registries.md#search). Sign it along with the index file
  (`--sign-key` does).
- **Publishing the files** (git, `rsync`, CI) is up to you.

When the default registry (or `--registry`) itself is a directory or
`file://` URL, `--index` isn't needed.

Dependencies of the package must come from the registry `--index` is a copy
of: the default registry, or the one named with `--registry`.

## API registries

A registry with an `api` URL in its `config.toml` accepts uploads over HTTP:

```toml
# config.toml at the root of the index
dl = "https://cdn.example.com/archives/{name}-{version}.tar.gz"
api = "https://registry.example.com/api"
```

`cx publish` and `cx yank` send the token stored with
[`cx login`](configuration.md#credentials) (or from `CX_TOKEN`,
`CX_TOKEN_<NAME>` or a [credential provider](configuration.md#credential-providers))
as `Authorization: Bearer <token>`, only to the API's host.

The API, for anyone writing a registry server:

| Request | Body | Meaning |
| --- | --- | --- |
| `PUT <api>/v1/packages/<name>/<version>` | the index entry, then the archive, then for each prebuilt binary its path and its bytes; each part preceded by its length as a 32-bit little-endian number | publish |
| `PUT <api>/v1/packages/<name>/<version>/yank` | empty | yank |
| `PUT <api>/v1/packages/<name>/<version>/unyank` | empty | undo a yank |
| `GET <api>/v1/search?q=<text>&limit=<n>` | | [search](registries.md#search): a `search.toml` of the matches, best first (optional) |
| `GET <api>/v1/checks/pending?platform=<platform>` | | versions [nobody has built](#building-what-is-published) on a platform, as `[[version]]` tables with `name` and `version` (optional) |
| `PUT <api>/v1/packages/<name>/<version>/check` | `platform = "linux-x86_64"` and `ok = true` | record a build result (optional) |
| `GET <api>/v1/packages/<name>/owners` | | the package's [owners](#package-owners): `owners = ["alice", "team:infra"]` (optional) |
| `PUT <api>/v1/packages/<name>/owners` | `owners = ["bob"]` | add owners |
| `DELETE <api>/v1/packages/<name>/owners` | `owners = ["bob"]` | remove owners |
| `POST <api>/v1/trusted-publishing/token` | `{"token": "<OIDC identity token>"}` | [trusted publishing](#trusted-publishing-from-ci): `{"token": "...", "expires": "<RFC 3339>", "packages": [...]}` (optional) |

- **A scoped package's `<name>`** is two path parts,
  `/v1/packages/acme/zlib/1.3.0`. No version is mistaken for a name, because
  versions start with a digit and names with a letter.
- **The index entry** is the exact `[[version]]` block to append to the
  package's index file, including the archive's `checksum`. The server should
  check that the checksum matches the archive and that the version is new.
  Its `[[version.binary]]` entries name the uploaded binaries by their path
  (`binaries/<name>/<version>/<file>`), with their checksums. A server that
  sets `published` itself ignores the client's (`cx publish` sends none).
- **A relative `api`** (`api = "api"`) is relative to the index URL.
- **Answers:** any 2xx is success. 401 means the token was missing or not
  accepted. For 403 (a valid token that may not do this) and any other
  status, cx shows the start of the response body as the reason.

## Running a registry: `cx-registry`

`cx-registry` is a small registry server that comes with cx. It serves a
static index directory and implements the API above on top of it, so a team
can run a private registry with authenticated uploads:

```console
$ cx-registry init /srv/cx --signing-key /etc/cx/index.key
$ cx-registry token add /srv/cx --name ci --scope publish
     Created token `ci`; it is shown only once:
cxr_0f3c…
$ cx-registry serve /srv/cx --listen 0.0.0.0:8080 --signing-key /etc/cx/index.key
   Listening on http://0.0.0.0:8080
```

Clients use it like any HTTP registry (`registries.company =
"https://cx.example.com"`) and publish to it with `cx publish`.

- **`init <ROOT>`** writes `config.toml` with `dl` and `api = "api"`. A
  relative `api` is relative to wherever clients find the index, so the
  server works behind a proxy without knowing its address. `--url <URL>`
  writes an absolute `api` instead. With `--signing-key`, it also signs
  `config.toml`.
- **`token add <ROOT> --name <NAME>`** prints a new token once and stores
  only its SHA-256 hash in `<ROOT>/.cx-registry/tokens.toml` (mode `0600`;
  `--tokens <FILE>` puts it elsewhere). `--scope` is `publish`, `yank`,
  `owners` or [`check`](#building-what-is-published) (repeatable; default `publish` and `yank`, and all three with
  `--user`), `--package <GLOB>` limits a token to some packages, and `--user
  <USER>` makes it a [user's token](#package-owners). `token list` and `token remove <ROOT> <NAME>` manage them. The
  server reads the file on every upload, so changes need no restart.
- **`serve <ROOT>`** listens on `--listen HOST:PORT` (default
  `127.0.0.1:8080`; port `0` picks a free one). Index files and archives are
  served with ETags, so clients' conditional requests work. Files and
  directories starting with `.` are never served. `--max-upload <MIB>` limits
  uploads (default 64); an upload may unpack to at most 16 times that.
  `--threads <N>` requests are handled at the same time (default 8).
- **Limits per user:** `--quota <MIB>` is what a user's published archives and
  prebuilt binaries may take together (then uploads fail with HTTP 403), and
  `--max-uploads-per-hour <N>` how often they may upload, accepted or not
  (HTTP 429). Both count for all of a user's tokens together, and for each
  repository and workflow that publishes with [trusted
  publishing](#trusted-publishing-from-ci). Tokens without a user are the
  administrator's and have no limits. Without these options there are none.

Before it writes anything, the server checks each upload: the token and its
scope, that the checksum matches the archive, that the archive contains
`<name>-<version>/cx.toml` with the same name and version as the URL, and
that the index entry is exactly what that `cx.toml` produces (so a client
can't publish dependencies its package doesn't have). Versions are never
replaced. With `--signing-key`, every index file it changes is signed again, and
so is `files.toml`, the [list of them](security.md#old-copies), which it also renews every day.
It answers `GET /api/v1/search` from a list it builds at start-up and keeps
current on every publish and yank, and writes the same list to `search.toml`
for static mirrors.

The index directory has the same layout as a static registry, so it can also
be served by any static web server, copied with `rsync`, or published to with
`cx publish --index`. Clients can publish at the same time; run only one
server per directory. The other `cx-registry` commands may run next to it. It
has no TLS; put it behind a reverse proxy such as Caddy or nginx for
`https://`.

### Web pages and download counts

`cx-registry serve` also is a website, for everyone who can read the index:

- **`/`** lists the packages, and `/packages/<name>/` shows one: its versions
  with a line to copy, features, dependencies, which packages use it, its
  README, its downloads, and the build results in the index's `checks.toml`, if
  [`cx index check`](registries.md#maintaining-an-index-of-upstream-libraries)
  recorded any. They are the pages `cx index site` writes, with `index.json`
  and `feed.xml`, and always up to date. An `index.html` of your own in the
  index directory replaces the first one. The README is that of the newest
  version, kept when it is published through the server.
- **`/source/<name>/<version>/`** shows the files of a published archive as
  text. Versions whose archive is on another server have none.
- **Downloads** are counted per version, once for every time the server sends
  an archive, in `<ROOT>/.cx-registry/downloads.toml`. cx downloads a version
  once per machine, and a proxy or CDN that answers from its cache isn't
  counted. The pages show new counts within a minute.

### Object stores

With `--storage`, the index, archives and prebuilt binaries live in a bucket of
an S3 object store (Amazon S3, Cloudflare R2, MinIO, Garage and others) instead
of the index directory:

```console
$ export AWS_ACCESS_KEY_ID=... AWS_SECRET_ACCESS_KEY=... AWS_REGION=eu-central-1
$ cx-registry serve /srv/cx --storage s3://my-packages/index
$ cx-registry serve /srv/cx --storage s3://my-packages --s3-endpoint https://<ACCOUNT>.r2.cloudflarestorage.com
```

- **What is where:** the bucket holds a complete static index, so clients can
  also read it through a CDN and need the server only to publish. `/srv/cx` keeps
  `config.toml`, which the server copies into the bucket when it starts, and
  `.cx-registry/` with users, tokens and the log. Back that directory up: it is
  never in the bucket.
- **An existing registry:** copy its files into the bucket first (all but
  `.cx-registry/`), e.g. with `aws s3 sync --exclude ".cx-registry/*"`.
- **When the store can't be reached,** requests fail; the server never takes
  that for a package that doesn't exist.
- One server per bucket, as with a directory.

### Accounts through GitHub

For a registry that anybody may publish to, people can make their accounts
themselves. [Register an OAuth app](https://github.com/settings/developers)
whose callback URL is `https://<HOST>/login/callback`, and write its client ID
into `<ROOT>/.cx-registry/github.toml`:

```toml
client-id = "Ov23li..."
min-account-age = "30d"       # refuse new users whose GitHub account is younger
scoped-only = true            # users start packages only in a scope (default: false)
# GitHub Enterprise Server:
# url = "https://github.corp.example"
# api = "https://github.corp.example/api/v3"
```

`cx-registry serve` then needs the app's secret in `CX_GITHUB_CLIENT_SECRET`,
and its own address as `api` in `config.toml` (`cx-registry init --url
https://cx.example.com`). The website gets the page `/account`:

- **Signing in** makes a [user](#package-owners) named after the GitHub account, in
  lower case. What counts afterwards is the account's number, so renaming it
  changes nothing, and nobody gets an account by taking an old name.
- **Tokens** are made and revoked there, for publishing, yanking or changing
  owners, for all of the user's packages or some. One is shown once.
- **Scopes:** a visitor can claim the [scope](#scoped-packages) with their GitHub name,
  and those of the organizations they administer, while nobody has them.
- **Existing users** are never handed to a GitHub account with the same name.
  Connect them yourself: `cx-registry user link <ROOT> alice --github-id <N>`,
  with the `id` from `https://api.github.com/users/<LOGIN>`.
- **Removing a user** (`cx-registry user remove`) also keeps their GitHub account
  out. `<ROOT>/.cx-registry/accounts.toml` lists the accounts.

The server asks GitHub for the account and its organizations while somebody
signs in, and doesn't keep GitHub's token. Sessions last eight hours and end
when the server restarts. Use [the limits](#running-a-registry-cx-registry)
(`--quota`, `--max-uploads-per-hour`) on such a registry.

### Building what is published

A worker can build every published version, so that its page shows where it
builds. The result is only shown: a version that fails can still be used.

```console
$ cx-registry token add /srv/cx --name worker --scope check
$ CX_TOKEN=cxr_... cx index check --pending --every 5m          # the default registry
$ CX_TOKEN_CORP=cxr_... cx index check --pending --registry corp --target aarch64-linux-gnu
```

It asks the registry for the versions without a result on its platform, builds
each like [`cx index check`](registries.md#maintaining-an-index-of-upstream-libraries),
and sends the result, which the server records in the index's `checks.toml`.
Without `--every`, it stops when nothing is left. Run one worker per platform.
A download that fails isn't a result; that version is tried again.

**A worker runs build scripts that strangers wrote.** They can read what the
worker can, including its token, and use its network. Run it as its own user in
a virtual machine or container that holds nothing else, never next to the
server. Its token can record build results, and nothing more.

On Linux, add `--isolated`: each package is then built in a
[container](registries.md#maintaining-an-index-of-upstream-libraries) without a network, which sees neither
the token nor the worker's files. That is one more wall, not a replacement for the machine of its own: a
container shares the kernel with its host.

### Package owners

In a larger company, asking the administrator for a token change for every
new package doesn't scale, and nobody records who owns what. `cx-registry`
can let the people who publish a package decide who else may:

```console
$ cx-registry user add /srv/cx alice                  # prints alice's first token
$ cx-registry team add /srv/cx infra --member alice --member carol
$ cx-registry token add /srv/cx --user alice --name laptop   # another token for alice
```

```console
$ cx owner list fmt-extras
alice
$ cx owner add fmt-extras bob            # bob may now publish and yank it
$ cx owner add fmt-extras team:infra     # every member of the team, too
$ cx owner remove fmt-extras bob
```

- **The first publish** with a user's token makes that user the package's
  only owner.
- **Publishing and yanking** with a user's token need that user to be an
  owner, directly or through a team, in addition to the token's scopes and
  package globs. Changing owners needs a user's token with the `owners` scope
  (which `user add` and `token add --user` give by default).
- **Owners can't remove the last owner.** The administrator can change
  anything with `cx-registry owner list|add|remove <ROOT> <PACKAGE> [OWNER]`,
  and has to give owners to packages published before owners existed: a
  user's token can't claim a package nobody owns.
- **Opt-in:** tokens without a user work as before (their scopes and package
  globs only), and can't change owners. `cx-registry user remove` removes a
  user, their tokens and their team memberships.
- **Files:** `<ROOT>/.cx-registry/users.toml` (users and teams) and
  `owners.toml` (package → owners), sorted and never served. Every publish,
  yank and owner change is appended to `<ROOT>/.cx-registry/log.toml` (time,
  action, package, version or owners, user and token name), so an
  administrator can answer "who published this?".
- **Static registries** have no server, so `cx owner` says so and fails.

### Scoped packages

A package can be named `<scope>/<name>`, such as `acme/zlib`. The scope says
who publishes it, and only its owners can publish anything in it, so nobody
else can take a name that looks like theirs. Names without a scope stay as
they are.

```toml
[package]
name = "acme/zlib"
```

On `cx-registry`, the administrator creates scopes and says who owns them:

```console
$ cx-registry scope add /srv/cx acme --owner team:infra --owner alice
$ cx-registry scope list /srv/cx
acme  owners=alice, team:infra
$ cx-registry scope remove /srv/cx acme --owner alice    # one owner
$ cx-registry scope remove /srv/cx acme                  # the scope
```

- **Names:** both parts follow the rules for package names, and there is one
  scope at most. `cx`, `std` and `cortex` are reserved, and two scopes can't
  differ only in case.
- **Publishing and yanking** a scoped package with a user's token needs that
  user to own the scope, directly or through a team, or to own the package.
  Publishing never creates a scope.
- **Owners of one package:** `cx owner add acme/zlib bob` lets `bob` publish
  that package without the rest of the scope. `cx owner list` shows both kinds.
- **Tokens without a user** publish what their package globs allow: `acme/*`
  is the scope, while `acme` is only the package of that name.
- **Handing a scope over** means changing its owners. Its packages keep their
  names, because lockfiles refer to them. Removing a scope leaves its packages
  published, and nobody can add to them until it's created again.
- **Files:** `<ROOT>/.cx-registry/scopes.toml` (scope → owners), never served;
  changes are in `log.toml` too.
- **Static registries** accept any scope: whoever can write to the index
  decides.

See [Scoped packages](dependencies.md#scoped-packages) for using one.

### Trusted publishing from CI

Instead of a long-lived token stored as a CI secret, `cx-registry` can trust
a GitHub Actions workflow: the job proves who it is with GitHub's OIDC
identity token, and gets a token that may publish only the trusted
packages, for 15 minutes.

On the server, the administrator says which workflow may publish which
package:

```console
$ cx-registry trust add /srv/index mylib --github octo-org/mylib --workflow release.yml \
    --environment release --audience cx.example.com
$ cx-registry trust list /srv/index
$ cx-registry trust remove /srv/index mylib
```

In the workflow, no secret, only the permission to ask for an identity token:

```yaml
permissions:
  id-token: write
steps:
  - run: cx publish --registry corp
```

- **`cx publish`** tries it first when the job offers an identity token
  (`ACTIONS_ID_TOKEN_REQUEST_URL`, set by GitHub with `id-token: write`) and
  no `CX_TOKEN`/`CX_TOKEN_<NAME>` is set, or when the registry's
  `credential-provider` list has `cx:trusted-publishing`. It asks GitHub for
  a token whose audience is the host of the registry's `api`, sends it to
  `POST <api>/v1/trusted-publishing/token` and publishes with the answer.
  When the registry refuses (no trust entry), cx says why and falls back to
  the usual credential providers. The exchanged token is never written to
  disk, and nothing but `cx publish` asks for one.
- **The server** checks the identity token's RS256 signature with the
  issuer's keys (from its OpenID configuration, or `--jwks <URL|FILE>`), its
  issuer, `--audience` and expiry, and the `repository`, `job_workflow_ref`
  (the workflow file) and `environment` claims against the trust entries.
  The token it issues lives in the server's memory only, so restarting the
  server invalidates it.
- **The log** records the identity (`github:octo-org/mylib release.yml
  (environment release)`) as the publishing token's name.
- **Files:** `<ROOT>/.cx-registry/trusted-publishing.toml`, never served.
- **Limits:** GitHub Actions only (`--issuer` takes another OIDC issuer
  with the same claims, such as GitHub Enterprise Server). Static
  registries have no server to exchange tokens. A `cx-registry` built for
  Windows can't check RS256 signatures yet and answers 501.

## Prebuilt binaries

`cx publish --binaries target/dist` also publishes the archives
[`cx dist`](distributing.md) wrote for this version (it reads
`dist-manifest.toml` and checks every archive against it). They go into the
index entry as `[[version.binary]]` and are stored by the registry at
`binaries/<name>/<version>/<file>`: copied there for a static index, and
uploaded with the package to `cx-registry`, which checks each one's
checksum before writing anything. `cx install` and `cx x` then use them
instead of compiling (see [Prebuilt binaries](installing.md#prebuilt-binaries)).

## Yanking

A yanked version stays in the registry, so lockfiles that pin it keep
working, but new resolutions don't pick it. For a static registry,
`cx yank` edits the `yanked` line of that version in place (`--index` for a
checkout). It's the one change to an index file that isn't an append.

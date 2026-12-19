# Distributing programs {#distributing}

`cx install` serves people who build from source. To ship your programs to
users, `cx dist` writes the release side: an archive per platform, checksums,
a manifest, optionally a signature and an SBOM, and install scripts.

```console
$ cx dist                           # the host only
$ cx dist --target x86_64-unknown-linux-musl
$ cx dist --all-targets             # every [dist] target cx finds a toolchain for here
$ cx dist --sign release.key        # also sign the manifest (a key from `cx index keygen`)
$ cx dist --manifest-only           # build nothing; describe the archives already in target/dist/
```

```toml
[dist]
targets = ["x86_64-unknown-linux-musl", "aarch64-apple-darwin"]   # for --all-targets
include = ["README.md", "LICENSE", "completions/*"]   # copied into every archive, next to the programs
installers = ["shell", "powershell"]  # install.sh and install.ps1
url = "https://github.com/me/mytool/releases"   # where the release files are served (needed by installers)
sbom = true                           # a CycloneDX SBOM next to the archives
profile = "release"                   # the default
strip = true                          # strip the programs (cmake --install --strip)
manifest = "release.toml"             # the manifest's name (default: dist-manifest.toml)
```

`cx dist` writes into `target/dist/`:

```
mytool-1.2.0-linux-x86_64.tar.gz                # the host: cx's platform name
mytool-1.2.0-x86_64-unknown-linux-musl.tar.gz   # --target: the triple
mytool-1.2.0-x86_64-pc-windows-msvc.zip         # Windows targets get a zip
mytool-1.2.0.cdx.json                           # with sbom = true
dist-manifest.toml                              # the archives, their platforms and SHA-256s
dist-manifest.toml.sig                          # with --sign
SHA256SUMS
install.sh, install.ps1                         # with installers
```

- **What's in an archive** is what `cx install` would install: the package
  is built with the `release` profile (or `[dist] profile`, or `--profile`)
  and installed with CMake's `bin` component. The programs sit in the top
  directory, `mytool-1.2.0-<platform>/`, where users look for them; anything
  else installed keeps its path, so [resources](package-layout.md#resources)
  sit in `share/<package>/` next to the programs, where `resource_dir()`
  finds them. `include` adds files of the package with
  their paths. A file named outright must exist; a glob may match nothing,
  for files a CI job generates on some platforms only.
- **Reproducible:** entries are sorted, owned by 0, and every entry's time
  is `SOURCE_DATE_EPOCH` (else the last commit's time, else 0); `.zip` files
  come from cx's own writer. The same programs give the same bytes.
  Combine it with a [reproducible profile](profiles.md#reproducible-builds)
  so the programs are the same too.
- **The manifest** (`[dist] manifest`, default `dist-manifest.toml`) has
  the layout of cx's own `cx-release.toml`: `version`,
  then one `[[asset]]` per archive with `platform`, `file` and `sha256`. It
  lists every archive of this version in `target/dist/`, so archives built on
  several machines can be collected there and described once with
  `cx dist --manifest-only`. Without `--sign`, an old signature is removed.
- **The install scripts** download the manifest from
  `<url>/latest/download/` (or `<url>/download/v<version>/` with
  `<NAME>_INSTALL_VERSION`), pick the archive for the machine (its platform,
  else a target triple for it, statically linked first on Linux), check its
  SHA-256 and copy the programs into `~/.local/bin` (`<NAME>_INSTALL_DIR`).
  That's GitHub's layout for release files, so uploading `target/dist/*` to
  a GitHub release is enough. `<NAME>` is the package name in capitals,
  with `-` as `_`.
- **Targets** need a toolchain for each triple ([Toolchains](toolchains.md));
  `--all-targets` skips the ones cx finds none for, with a note.
- **In a workspace,** pick the member with `-p`.

`cx dist` stops at files: uploading them is the CI's job (see
[CI](ci.md)). `.deb`, `.rpm`, MSI and Homebrew formulas are out of scope.

cx's own releases are made this way: cortex's `cx.toml` has a `[dist]`
table, each release job runs `cx dist` on its platform (with
`LDFLAGS=-static` for the static Linux build), and the publishing job runs
`cx dist --manifest-only --sign` to write `cx-release.toml`.

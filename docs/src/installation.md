# Installation {#installation}

Install a release with the install script, or build cx from source with CMake.

## Installing a release

On Linux and macOS:

```sh
curl -LsSf https://github.com/AKJ7/cortex/releases/latest/download/install.sh | sh
```

On Windows (PowerShell):

```powershell
powershell -ExecutionPolicy Bypass -c "irm https://github.com/AKJ7/cortex/releases/latest/download/install.ps1 | iex"
```

- **Where it goes:** `cx` and `cx-registry` go into `~/.local/bin` (on Windows
  `%USERPROFILE%\.local\bin`, which the script adds to your `PATH`). Set
  `CX_INSTALL_DIR` to choose another directory. On Windows,
  `CX_NO_MODIFY_PATH=1` leaves `PATH` alone.
- **Which version:** the latest release, or `CX_INSTALL_VERSION=1.6.0`.
- **What's checked:** the script checks the archive against the SHA-256 in the
  release's `cx-release.toml`.
- **Platforms:** Linux (x86-64 and aarch64), macOS 13.3 or newer (Intel and
  Apple silicon) and Windows (x86-64). The Linux build is a static binary that
  runs on any distribution. The Windows build needs no Visual C++
  redistributable.

You can also download an archive from the
[releases page](https://github.com/AKJ7/cortex/releases) and put its programs
anywhere. Each release lists the archives' checksums in `SHA256SUMS`, and has
GitHub build provenance (`gh attestation verify <file> --repo AKJ7/cortex`).

## Package managers

The same release archives are packaged for these package managers, after
each stable release:

| Package manager | Install | Update |
| --- | --- | --- |
| Homebrew (macOS, Linux) | `brew install AKJ7/cx/cx` | `brew upgrade cx` |
| Scoop (Windows) | `scoop bucket add cx https://github.com/AKJ7/scoop-cx`, then `scoop install cx/cx` | `scoop update cx` |
| winget (Windows) | `winget install AKJ7.cx` | `winget upgrade AKJ7.cx` |
| uv, pipx or pip (anywhere Python runs) | `uv tool install cx-bin` or `pipx install cx-bin` | `uv tool upgrade cx-bin` |
| AUR (Arch Linux) | `paru -S cx-bin` (or another AUR helper) | `paru -Syu` |
| Nix | `nix run github:AKJ7/cortex`, `nix profile install github:AKJ7/cortex` | `nix profile upgrade cx` |
| Docker | `docker run --rm -v "$PWD:/src" ghcr.io/akj7/cx cx build` | pull a newer tag |

- **The same program everywhere:** every package installs the release's own
  `cx` and `cx-registry`, unchanged, so the checksums in `SHA256SUMS` match
  what a package manager installed.
- **Names:** on PyPI and the AUR, `cx` is taken, so the package is called
  `cx-bin`. It still installs a `cx` program.
- **Completions and man pages:** Homebrew, the AUR and Nix install them where
  your shell and `man` look. The PyPI package installs the man pages into the
  environment's `share/man/man1`.
- **Docker:** the image `ghcr.io/akj7/cx` (tags `<version>` and `latest`) has
  cx, CMake, Ninja, git and a managed Clang, with `CC` and `CXX` set to that
  Clang. It's for CI systems other than GitHub Actions, which has
  [its own action](ci.md).
- **New releases:** winget and the AUR show a new version once their
  maintainers or mirrors have picked it up, which can take a few days.

## Shell completions

`cx completions <shell>` prints a script that completes commands, options and
their values on Tab, including the project's binaries, examples, tests,
features, profiles, members and dependencies:

```sh
# bash (needs the bash-completion package)
cx completions bash > ~/.local/share/bash-completion/completions/cx
# zsh: a directory in $fpath, e.g. with `fpath+=(~/.zfunc)` before `compinit` in ~/.zshrc
cx completions zsh > ~/.zfunc/_cx
# fish
cx completions fish > ~/.config/fish/completions/cx.fish
# PowerShell
cx completions powershell >> $PROFILE
```

Or load it each time the shell starts: `eval "$(cx completions bash)"` in
`~/.bashrc`, `source <(cx completions zsh)` in `~/.zshrc` (after `compinit`).
Release archives also carry the four scripts in `completions/`. Regenerate
the script after updating cx, so new commands and options are in it. External
`cx-<name>` commands and `[alias]` names are completed too, but not their
arguments.

## Man pages

`cx completions man <dir>` writes a man page for cx and one for every command
and subcommand (`cx.1`, `cx-build.1`, `cx-cache-gc.1`, ...) into a directory:

```sh
cx completions man ~/.local/share/man/man1
man cx-build
```

The pages come from the same command table as `--help` and the
[commands reference](reference/commands.md): the synopsis, the command's
description, each argument and option with its values and details, and the
related pages. The release archives for Linux and
macOS carry them in `share/man/man1/`, and `install.sh` puts them into
`~/.local/share/man/man1` (`CX_INSTALL_MAN_DIR` picks another directory,
`none` skips them). Regenerate them after updating cx.

## Updating cx

```sh
cx self update            # the latest release
cx self update 1.0.0      # a specific version (also an older one)
cx self update --dry-run  # only show what would be installed
cx self version           # this cx's version, platform and path
```

`cx self update` replaces the running `cx`, and the `cx-registry` next to it,
with a release's build:

- **Checks before replacing anything:** the archive must match the SHA-256 in
  `cx-release.toml`, and once releases are signed, `cx-release.toml.sig` must
  be valid for cx's built-in release key. The new `cx` must run and report the
  expected version.
- **Package managers:** a cx installed by a package manager is left to it,
  and the error names the command that updates it. cx recognizes the
  packages above by the `share/cx/install-channel` file they install next to
  `bin/`, and installs from Homebrew, Nix, Scoop, winget, pipx, uv, a Python
  virtual environment or the system's package manager (`/usr/bin`) by their
  paths.
- **Permissions:** cx must be able to write to its own directory.
- **Network:** it needs the network (`--offline` makes it fail). A proxy or
  mirror with the same layout as GitHub's releases works with
  `CX_SELF_UPDATE_URL`; see [Environment variables](reference/environment.md).

## Building from source

### Requirements

- **To build cx:** CMake 3.28 or newer, a C++23 compiler (GCC 14+,
  Clang 19+, or MSVC from Visual Studio 2022; Clang 18 only with libc++, since
  libstdc++ hides `std::expected` from it), and network access the first
  time you configure.
- **To use cx:**
  - a C and C++ compiler
  - `git`, for git dependencies

  cx unpacks `.tar.gz` and `.zip` archives itself, so it doesn't need `tar`.
- **Installed for you:** CMake (3.25 or newer), Ninja, clang-format and
  clang-tidy. cx uses the ones in `PATH`, and downloads a pinned release of
  any that is missing the first time it's needed. Ninja is the exception on
  Windows. See [External tools](external-tools.md).

### Building

```sh
git clone https://github.com/AKJ7/cortex.git
cd cortex
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
cmake --install build          # installs `cx` (add --prefix ~/.local for a user install)
```

The first configure downloads and builds cx's dependencies, **libcurl** and,
on Linux and macOS, **mbedTLS**, which cx uses for HTTPS registries. On
Windows, libcurl uses Schannel, Windows' own TLS, with the system certificate
store. Two smaller ones are **Monocypher** (signatures) and **miette** with its
**result** library (the source lines in error messages). The dependencies are pinned to release archives by SHA-256 in
`cmake/Dependencies.cmake`. This takes a minute or two, once.

### Windows

Build cx from a "Developer PowerShell for VS 2022" (or any shell where
`cl.exe` is set up), so that CMake finds MSVC:

```powershell
cmake -S . -B build
cmake --build build --config Release
```

- **Using cx** needs no developer prompt: it
  [finds MSVC itself](toolchains.md#windows).
- **Generators:** cx uses Ninja when it's installed, also the one that comes
  with Visual Studio. Otherwise CMake picks the Visual Studio generator, and
  cx passes `--config` to it. cx doesn't download Ninja automatically on
  Windows. Set `tools.ninja = "managed"` to download it anyway (see
  [External tools](external-tools.md)).
- **Paths:** cx's cache is in `%LOCALAPPDATA%\cx`, and its configuration in
  `%APPDATA%\cx`.
- **Programs:** cx runs programs directly, never through a shell, so a tool
  that is only a `.bat` or `.cmd` file can't be used as `cmake` or `git`.
- **Status:** CI builds cx with MSVC and runs the unit tests, the end-to-end
  tests (under Git Bash) and a build of cx with itself. Building cx itself with
  MinGW isn't tested in CI; building *your* projects
  [with MinGW-w64](toolchains.md#windows-programs-with-mingw-w64) is, on Linux.

### Building cx with cx

cortex is also a cx package: the repository's `cx.toml` describes it. Once you
have a `cx`, it can build and test itself:

```sh
cx build --release      # target/release/cx
cx test                 # the unit tests (tests/unit/, one test program)
```

- **The CMake build stays the primary build:** it needs no `cx`, so it's how
  cx is bootstrapped, and it also runs the end-to-end tests.
- **The same dependencies:** `cx.toml` depends on `cmake/deps`, a small CMake
  project that includes `cmake/Dependencies.cmake`, so both builds fetch the
  same pinned libcurl, mbedTLS, Monocypher and miette.
- **One version:** `package.version` in `cx.toml`. The CMake build reads it
  from there and checks that the `CX_VERSION` define in `[build]` agrees.

## Checking the installation

```console
$ cx --version
cx 1.6.0
```

To run cx's own test suite:

```sh
ctest --test-dir build --output-on-failure
```

The end-to-end tests run fully offline. They use local git repositories and a
local registry served on `127.0.0.1`.

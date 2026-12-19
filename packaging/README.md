# Packaging

The packages that install cx through package managers. Every one repackages a
release's archives as they are, so the SHA-256 in a release's `SHA256SUMS`
identifies what each channel installed. `.github/workflows/release.yml` writes
them after each stable release with `render.py` and publishes each channel
whose credentials the repository has (see the comment at the top of the
workflow).

| Channel | Files | Install command |
| --- | --- | --- |
| Homebrew (tap `AKJ7/homebrew-cx`) | `homebrew/cx.rb.in` | `brew install AKJ7/cx/cx` |
| Scoop (bucket `AKJ7/scoop-cx`) | `scoop/cx.json.in` | `scoop bucket add cx https://github.com/AKJ7/scoop-cx`, `scoop install cx/cx` |
| winget (`AKJ7.cx`) | `winget/*.yaml.in` | `winget install AKJ7.cx` |
| PyPI (`cx-bin`) | `render.py`'s wheels, `pypi/README.md` | `uv tool install cx-bin`, `pipx install cx-bin` |
| AUR (`cx-bin`) | `aur/PKGBUILD.in`, `aur/.SRCINFO.in` | `paru -S cx-bin` |
| Nix | `../flake.nix`, `nix/release.json` | `nix run github:AKJ7/cortex` |
| Docker (`ghcr.io/akj7/cx`) | `docker/Dockerfile` | `docker run --rm ghcr.io/akj7/cx cx --version` |

`cx` is short and taken in some package sets: where it is, the package is
called `cx-bin` (PyPI, the AUR), and it still installs a `cx` program.

## Telling `cx self update` about a channel

`cx self update` leaves an install to the package manager that made it. Each
package writes `share/cx/install-channel` next to the `bin/` directory it
installs cx into (`<bin>/../share/cx/install-channel`), whose first line names
the channel and its update command, as `cx self update`'s error message shows
it. Installs without that file are recognized by their paths (Homebrew's
Cellar, the Nix store, Scoop's and winget's package directories, pipx and uv
tool environments): see `managed_elsewhere` in
`src/cx/commands/self_update.cpp`.

## Changing a template

Templates use `@VERSION@`, `@PKGVER@` (the version with `-` as `_`, for the
AUR), and per platform `@URL_<PLATFORM>@` and `@SHA256_<PLATFORM>@`
(`@SHA256_<PLATFORM>_UPPER@` in capitals), where `<PLATFORM>` is the platform
name in capitals with `_`, e.g. `LINUX_X86_64`. Check a change with

```sh
python3 -I packaging/test_render.py
```

which renders every package from a fake release (CI runs it too).

# Environment variables {#reference-environment}

| Variable | Meaning |
| --- | --- |
| `CX_REGISTRY` | URL of the default registry (wins over `registries.default`) |
| `CX_REGISTRY_<NAME>` | URL of the registry named `<name>` (upper-cased, `-` becomes `_`) |
| `CX_REGISTRY_MIRROR` | where the default registry is downloaded from (wins over `registries.default.mirror`; see [Mirrors](../registries.md#mirrors)); its identity in `cx.lock` stays the registry's URL |
| `CX_REGISTRY_MIRROR_<NAME>` | the same for the registry named `<name>` (so a registry can't be named `mirror` or `mirror-*` and also be configured by environment variable) |
| `CX_TOKEN` | token for the default registry (wins over `credentials.toml`) |
| `CX_TOKEN_<NAME>` | token for the registry named `<name>` |
| `ACTIONS_ID_TOKEN_REQUEST_URL`, `ACTIONS_ID_TOKEN_REQUEST_TOKEN` | set by GitHub Actions (with `id-token: write`): `cx publish` trades the job's identity for a token ([trusted publishing](../publishing.md#trusted-publishing-from-ci)) unless a `CX_TOKEN` variable is set |
| `CC`, `CXX` | the C and C++ compilers (win over `[toolchain]`, `compiler` included) |
| `CMAKE_TOOLCHAIN_FILE` | a CMake toolchain file for every build, with either [backend](../toolchains.md#build-backends); a target's `cmake-toolchain-file` wins |
| `CX_COMPILER_CACHE` | the compiler launcher (wins over `build.compiler-cache`) |
| `CX_BUILD_COMPILE_COMMANDS` | `root`, `none` or a directory: where cx links `compile_commands.json` for editors (wins over `build.compile-commands`; see [Editors](../dev-tools.md#editors)) |
| `CX_ARTIFACT_CACHE` | `1` turns the artifact cache on, `0` off (wins over `build.artifact-cache`) |
| `CX_ARTIFACT_STORE` | the shared artifact store (wins over `build.artifact-store`; see [Build caches](../build-cache.md#a-shared-artifact-store)) |
| `CX_ARTIFACT_STORE_WRITE` | `1` uploads new artifacts to the store (wins over `build.artifact-store-write`) |
| `CX_GITHUB_CLIENT_SECRET` | `cx-registry serve`: the secret of the OAuth app for [accounts through GitHub](../publishing.md#accounts-through-github) |
| `AWS_ACCESS_KEY_ID`, `AWS_SECRET_ACCESS_KEY`, `AWS_REGION` | `cx-registry serve --storage s3://...`: the credentials and region of the [object store](../publishing.md#object-stores) |
| `CX_TOKEN_ARTIFACT_STORE` | token for uploading to the artifact store |
| `CX_CACHE_AUTO_GC` | an age like `90d`: clean up the cache automatically (wins over `cache.auto-gc`) |
| `CX_INSTALL_ROOT` | where `cx install` installs (default: `~/.local`) |
| `CX_BUILD_BACKEND` | `cmake`, `ninja` or `auto`: how cx builds (wins over `build.backend`; see [Build backends](../toolchains.md#build-backends)) |
| `CX_MODULE_SCAN` | `text` or `p1689`: how the Ninja backend finds C++ modules (wins over `build.module-scan`; see [Scanning for modules](../modules.md#scanning-for-modules)) |
| `CX_CMAKE`, `CX_NINJA`, `CX_CLANG_FORMAT`, `CX_CLANG_TIDY`, `CX_DOXYGEN`, `CX_PYTHON`, `CX_SCONS`, `CX_VCPKG`, `CX_MAKE`, `CX_AUTORECONF`, `CX_LLVM_PROFDATA`, `CX_LLVM_COV`, `CX_GCOV`, `CX_PKG_CONFIG` | `auto`, `system`, `managed`, or a program (win over `tools.<name>`; see [External tools](../external-tools.md)) |
| `VCPKG_ROOT` | the vcpkg checkout whose `vcpkg` cx runs for [vcpkg dependencies](../dependencies.md#vcpkg), before `vcpkg` in PATH |
| `VCPKG_DEFAULT_TRIPLET`, `VCPKG_DEFAULT_HOST_TRIPLET` | the vcpkg triplet to install ports for (the host one for build-dependencies of a cross build); default: from the platform |
| `CX_TOOLS_MIRROR` | where to download pinned tools from (wins over `tools.mirror`) |
| `CX_HOME` | cx's cache directory (default: `$XDG_CACHE_HOME/cx`, else `~/.cache/cx`; on Windows `%LOCALAPPDATA%\cx`) |
| `CX_VENDOR` | build from this vendor directory (wins over `source.vendor`) |
| `CX_AUDIT_DB` | advisory database for `cx audit` (wins over `audit.database`) |
| `CX_OFFLINE` | any value except `0` works like `--offline`; `0` overrides `net.offline = true` |
| `CX_DENY_WARNINGS` | any value except `0`, `false`, `no` and `off` works like `--deny-warnings`: the package's warnings are errors (see [Warnings and lints](../profiles.md#warnings-and-lints)) |
| `CX_OUT_DIR`, `CX_RESULT_FILE`, `CX_TARGET_OS`, ... | set by cx for [build scripts](../build-scripts.md#what-the-script-gets) (`build.c`, `build.cpp`), which get no other variables of cx's environment |
| `CX`, `CX_TERM_COLOR`, `CX_VERBOSE`, `CX_QUIET` | set by cx for [external commands](../extending.md#what-the-program-gets): the running cx, the color choice, `-v` and `-q` (cx itself doesn't read them) |
| `CX_SELF_UPDATE_URL` | where `cx self update` and the install scripts find releases (default: `https://github.com/AKJ7/cortex/releases`); a mirror, or a local directory, with GitHub's layout: `latest/download/<file>` and `download/v<version>/<file>` |
| `CX_SELF_UPDATE_KEYS` | the public keys (`ed25519:...`, comma-separated) that must sign a release's `cx-release.toml`, instead of cx's built-in release keys (for releases you re-sign yourself) |
| `CX_INSTALL_DIR` | install scripts only: where to put `cx` and `cx-registry` (default: `~/.local/bin`) |
| `CX_INSTALL_VERSION` | install scripts only: the version to install (default: the latest) |
| `XDG_CONFIG_HOME` | where `cx/config.toml` and `cx/credentials.toml` live (default: `~/.config`; on Windows `%APPDATA%`) |
| `PKG_CONFIG_PATH`, `PKG_CONFIG_LIBDIR`, `PKG_CONFIG_SYSROOT_DIR` | read by pkg-config for [pkg-config dependencies](../dependencies.md#pkg-config); cx sets the last two from the sysroot when cross-compiling, unless `PKG_CONFIG_LIBDIR` is set |
| `SSL_CERT_FILE` | CA bundle for HTTPS, instead of the one detected when cx was built |
| `NO_COLOR` | disables colors (unless `--color=always`) |
| `NO_GRAPHICS` | shows the source lines below an error as sentences, for screen readers, instead of a drawing |
| `CLICOLOR_FORCE`, `FORCE_COLOR` | any value except `0` enables colors even when output isn't a terminal |
| `TERM=dumb` | disables colors |

## What's in the cache

| Path under `CX_HOME` | Contents |
| --- | --- |
| `git/db/` | bare repositories of git dependencies, holding only the fetched commits (`--depth 1`) |
| `git/checkouts/` | one checkout per locked commit |
| `registry/<hash>/index/` | cached index files, with their HTTP validators |
| `registry/<hash>/archives/` | downloaded package archives |
| `registry/<hash>/src/` | unpacked package sources |
| `artifacts/` | compiled dependencies ([Build caches](../build-cache.md)) |
| `install/` | build trees of `cx install` |
| `patched/<name>-<version>-<hash>/` | dependencies' sources with `[patch]` files applied ([Patching a dependency](../dependencies.md#patching-a-dependency)) |
| `bin/` | searched for `cx-<name>` [external commands](../extending.md#external-commands) |
| `last-use.toml` | when cx last used each entry, for `cx cache gc` |
| `tools/<tool>-<version>-<platform>/` | downloaded CMake, Ninja, clang-format, clang-tidy, Doxygen, Python and SCons ([External tools](../external-tools.md)) |
| `toolchains/<family>-<version>-<platform>/` | managed compilers ([Toolchains](../toolchains.md#managed-compilers)) |

Deleting the cache is always safe. cx downloads again what it needs, or
reports an error in `--offline` mode. `cx cache gc` removes only what wasn't
used for a while ([Build caches](../build-cache.md#cleaning-up-the-cache)).

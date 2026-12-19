#pragma once

// `cx self update`: replaces the running cx (and the `cx-registry` next to it) with a
// release from GitHub, like `uv self update` and `rustup self update`.
//
// Every release has a `cx-release.toml` next to its archives (written by
// `.github/workflows/release.yml`):
//
//   version = "0.0.5"
//
//   [[asset]]
//   platform = "linux-x86_64"            # provision::host_platform()
//   file = "cx-0.0.5-linux-x86_64.tar.gz"
//   sha256 = "<64 hex characters>"
//
// cx downloads `<base>/latest/download/cx-release.toml` (or, for one version,
// `<base>/download/v<version>/cx-release.toml`), which is GitHub's layout for release
// files, then the archive for its platform from `<base>/download/v<version>/<file>`,
// checks its SHA-256, checks that the new program runs and reports that version, and
// renames it over the old one. With release keys (kReleaseKeys or
// `CX_SELF_UPDATE_KEYS`), `cx-release.toml.sig` must hold a valid signature too.

#include "cx/resolve/semver.hpp"
#include "cx/support/error.hpp"

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cx::self_update {

/// Where releases come from, unless `CX_SELF_UPDATE_URL` says otherwise (a mirror, or a
/// local directory with the same layout).
inline constexpr std::string_view kDefaultUrl = "https://github.com/AKJ7/cortex/releases";

/// The public keys (`ed25519:...`, comma-separated) that sign `cx-release.toml`. Empty
/// until the project has a release key: then updates are checked against the archives'
/// SHA-256 only, which comes over HTTPS from the same host. Once a key is listed here,
/// every update must be signed by it. Create one with `cx index keygen`, store the
/// secret as the `CX_RELEASE_SIGNING_KEY` secret of the repository, and add the public
/// key here.
inline constexpr std::string_view kReleaseKeys = "";

struct Asset {
    std::string platform; // "linux-x86_64", ...
    std::string file;     // a file name, no directories
    std::string sha256;   // 64 lowercase hex characters
};

struct Release {
    Version version;
    std::vector<Asset> assets; // sorted by platform, one per platform
};

/// Parses a `cx-release.toml`.
Result<Release> parse_release(std::string_view text, std::string_view source_name = "cx-release.toml");

/// The text of a `cx-release.toml` (the release workflow writes the same format).
std::string format_release(const Release& release);

/// The asset for `platform`, or nullptr.
const Asset* find_asset(const Release& release, std::string_view platform);

/// `<base>/latest/download/<file>`, or for a version `<base>/download/v<version>/<file>`.
std::string release_file_url(std::string_view base, const std::optional<Version>& version, std::string_view file);

/** The file a package manager's cx package installs to say it owns cx, relative to the program's directory. */
inline constexpr std::string_view kChannelMarker = "../share/cx/install-channel";

/**
 * @brief Which package manager installed cx at `program`, if any.
 *
 * The packages cx's release workflow writes (Homebrew, PyPI, the AUR, Nix, Docker) install
 * kChannelMarker next to the program, whose first line names the channel and how to update
 * through it. Installs without one are recognized by their paths: Homebrew's Cellar, the Nix
 * store, Scoop's and winget's package directories, pipx's and uv's tool environments, a
 * Python virtual environment, and the system's `/usr/bin`.
 *
 * @param program The absolute path of the cx program, symbolic links resolved
 * @return The package manager and its update command, for the message; nullopt if
 *         `cx self update` may replace the program
 */
std::optional<std::string> managed_elsewhere(const std::filesystem::path& program);

struct Options {
    std::optional<std::string> version; // a version to install (also older ones); default: the latest
    bool dry_run = false;               // only say what would happen
};

/// `cx self update [VERSION] [--dry-run]`.
Result<int> update(const Options& options);

} // namespace cx::self_update

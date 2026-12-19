/**
 * @file dist.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief `cx dist`: release archives of a package's programs, their manifest, checksums and install scripts.
 *
 * Each build (the host, or one `--target`) is installed like `cx install` does (component `bin`) into a
 * staging directory, its programs moved from `bin/` to the top (where users and older `cx self update`s
 * look for them), and packed into `<name>-<version>-<platform>.tar.gz` (`.zip` for Windows), with
 * every entry's time from `SOURCE_DATE_EPOCH`, so the same build gives the same bytes. The manifest,
 * `dist-manifest.toml`, has the layout of cx's own `cx-release.toml` (self_update.hpp); it lists every
 * archive of the version in the output directory, so archives built on several machines can be
 * collected there and described once (`cx dist --manifest-only`).
 */
#pragma once

#include "cx/commands/self_update.hpp"
#include "cx/resolve/semver.hpp"
#include "cx/support/error.hpp"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cx::dist {

/** @brief The manifest's file name in the output directory, unless `[dist] manifest` names another. */
inline constexpr std::string_view kManifestFile = "dist-manifest.toml";

/** @brief A file of an archive, relative to its top directory. */
struct File {
    /** `/`-separated, e.g. `bin/mytool`. */
    std::string path;
    std::string content;
    bool executable = false;
};

/**
 * @brief The platform a build is named after.
 *
 * @param triple `--target`, or nullopt for the host
 * @return cx's own name for the host (`linux-x86_64`, as `provision::host_platform()`), else the triple
 */
std::string platform_name(const std::optional<std::string>& triple);

/**
 * @brief Whether a build's programs are for Windows, which get a `.zip` instead of a `.tar.gz`.
 *
 * @param triple `--target`, or nullopt for the host
 * @return Whether the target's operating system is Windows
 */
bool for_windows(const std::optional<std::string>& triple);

/**
 * @brief The file name of an archive: `mytool-1.2.0-linux-x86_64.tar.gz`.
 *
 * @param name The package
 * @param version Its version
 * @param platform platform_name()'s value
 * @param zip `.zip` instead of `.tar.gz`
 * @return The file name
 */
std::string archive_name(std::string_view name, std::string_view version, std::string_view platform, bool zip);

/**
 * @brief Packs files into an archive below one top directory.
 *
 * @param files The files, relative to the top directory
 * @param top The top directory (the archive's name without its extension)
 * @param zip A zip archive instead of a .tar.gz
 * @param mtime Every entry's time, in Unix seconds
 * @return The archive's bytes, or an error for a path the format can't store
 */
Result<std::string> pack(const std::vector<File>& files, std::string_view top, bool zip, std::int64_t mtime);

/**
 * @brief The files of an archive: everything staged below `stage` (programs from `bin/` at the top) plus the
 *        package's `include` files.
 *
 * @param stage Where `cmake --install` put the programs
 * @param package_root The package's directory, which `include` is relative to
 * @param include `[dist] include`: files or globs
 * @return The files, sorted, or an error for an `include` file (not a glob) that doesn't exist
 */
Result<std::vector<File>> collect(const std::filesystem::path& stage, const std::filesystem::path& package_root,
                                  const std::vector<std::string>& include);

/**
 * @brief The manifest of every archive of `name` `version` in `dir`.
 *
 * @param dir The output directory
 * @param name The package
 * @param version Its version
 * @return The release, assets sorted by platform, or an error when there are none
 */
Result<self_update::Release> scan(const std::filesystem::path& dir, std::string_view name, const Version& version);

/**
 * @brief The `SHA256SUMS` file of a release, as `sha256sum` writes it.
 *
 * @param release The release
 * @return One `<sha256>  <file>` line per asset
 */
std::string sha256sums(const self_update::Release& release);

/** @brief What an install script installs, and from where. */
struct Installer {
    /** The package. */
    std::string name;
    /** `[dist] url`: releases in GitHub's layout. */
    std::string url;
    /** The manifest's file name (`[dist] manifest`). */
    std::string manifest = std::string{kManifestFile};
};

/**
 * @brief `install.sh`, for Linux and macOS: downloads the archive for the machine, checks its SHA-256
 *        against the manifest and copies its programs (the executables at its top) into `~/.local/bin`.
 *
 * @param installer The package and its release URL
 * @return The script
 */
std::string shell_installer(const Installer& installer);

/**
 * @brief `install.ps1`, for Windows: the same as shell_installer().
 *
 * @param installer The package and its release URL
 * @return The script
 */
std::string powershell_installer(const Installer& installer);

} // namespace cx::dist

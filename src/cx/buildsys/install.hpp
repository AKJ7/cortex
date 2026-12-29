/**
 * @file install.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief `cx install` and `cx uninstall`: installing a package into a prefix, and removing it again.
 *
 * Installs a package's binaries (and, with `--lib`, its library, headers and CMake package
 * config), and records every installed file in `<root>/.cx-installed.toml`.
 */
#pragma once

#include "cx/support/error.hpp"

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cx::install {

inline constexpr std::string_view kRecordFile = ".cx-installed.toml";

/** @brief An installed package, as `.cx-installed.toml` records it. */
struct Record {
    std::string name;
    std::string version;
    std::string source;
    /** Relative to the root, `/`-separated, sorted. */
    std::vector<std::string> files;
};

/**
 * @brief Where `cx install` installs without `--root`.
 *
 * @return `$CX_INSTALL_ROOT`, else `~/.local` (`%LOCALAPPDATA%/cx/install` on Windows), or an error if none is known
 */
Result<std::filesystem::path> default_root();

/**
 * @brief Reads the installed packages of a prefix.
 *
 * @param root The prefix
 * @return The records (none without a record file), or an error if the file is invalid
 */
Result<std::vector<Record>> read_records(const std::filesystem::path& root);

/**
 * @brief Writes the installed packages of a prefix.
 *
 * @param root The prefix
 * @param records Every package installed there
 * @return Nothing, or an error if the file can't be written
 */
Result<void> write_records(const std::filesystem::path& root, std::vector<Record> records);

/**
 * @brief Reads the files listed in an `install_manifest_<component>.txt` that CMake wrote.
 *
 * @param text The manifest: one absolute path per line, with CRLF line ends on Windows
 * @param root The prefix
 * @return The files, relative to `root` where they are below it, sorted
 */
std::vector<std::string> manifest_files(std::string_view text, const std::filesystem::path& root);

/**
 * @brief Runs `cmake --install` for `components` (or copies the Ninja backend's list).
 *
 * @param build_dir The build tree
 * @param root The prefix
 * @param components The install components, e.g. `bin`
 * @param config The build type, for multi-config generators
 * @param strip Strip the installed programs (`cmake --install --strip`; the Ninja backend's copies aren't)
 * @return The installed files, relative to `root`
 */
Result<std::vector<std::string>> run(const std::filesystem::path& build_dir, const std::filesystem::path& root,
                                     const std::vector<std::string>& components, std::string_view config,
                                     bool strip = false);

/**
 * @brief Removes files and then the directories they leave empty.
 *
 * @param root The prefix
 * @param files The files, relative to `root`; missing ones are skipped
 * @return The number of files removed, or an error if one can't be removed
 */
Result<std::size_t> remove_files(const std::filesystem::path& root, const std::vector<std::string>& files);

} // namespace cx::install

/**
 * @file reproducible.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Reproducible builds (roadmap 52): path maps, `SOURCE_DATE_EPOCH`, the hashes of a
 *        build's outputs and their comparison for `cx verify --rebuild`.
 *
 * The compiler and linker flags themselves are in the generated CMake (`cmake_gen.cpp`,
 * `CX_REPRODUCIBLE`), per compiler; this file decides the values cx passes in.
 */
#pragma once

#include "cx/support/error.hpp"

#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cx::reproducible {

/** @brief What absolute paths become in compiled output. */
inline constexpr std::string_view kProjectPrefix = ".";
inline constexpr std::string_view kCachePrefix = "/cx";

/**
 * @brief The `<from>=<to>` path maps of a build: the project to `.`, cx's cache to `/cx`.
 *
 * The cache comes last: GCC and Clang apply the last matching map, so a cache inside the
 * project (a `CX_HOME` under it) still maps to `/cx`.
 *
 * @param project The project's (or workspace's) root directory
 * @param cache cx's cache directory, if known
 * @return The maps, with `/` separators
 */
std::vector<std::string> prefix_maps(const std::filesystem::path& project,
                                     const std::optional<std::filesystem::path>& cache);

/**
 * @brief Chooses `SOURCE_DATE_EPOCH`: the environment's, else the last commit's time, else 0.
 *
 * @param from_environment `SOURCE_DATE_EPOCH` as set, if it is
 * @param last_commit The time of the project's last git commit (`git log -1 --format=%ct`), if any
 * @return The seconds since 1970, as text; an error if the environment's value isn't a number
 */
Result<std::string> source_date_epoch(const std::optional<std::string>& from_environment,
                                      const std::optional<std::string>& last_commit);

/**
 * @brief The time of the last commit of the git work tree around `dir`.
 *
 * @param dir A directory
 * @return The seconds since 1970, or nullopt outside git (or without git)
 */
std::optional<std::string> last_commit_time(const std::filesystem::path& dir);

/** @brief The name of the file a reproducible build writes into `target/<profile>/`. */
inline constexpr std::string_view kOutputsFile = "cx-outputs.sha256";

/** @brief Output files by their path relative to the output directory, with SHA-256 hashes. */
using Outputs = std::map<std::string, std::string>;

/**
 * @brief Hashes output files.
 *
 * @param output_dir The build's `target/<profile>/`
 * @param files The binaries and libraries it built; missing ones are skipped
 * @return Their hashes by relative path, or an error if one can't be read
 */
Result<Outputs> hash_outputs(const std::filesystem::path& output_dir, const std::vector<std::filesystem::path>& files);

/**
 * @brief Writes outputs as `sha256sum` would: `<hex>  <path>` lines, sorted.
 *
 * @param outputs The hashes
 * @return The file's text
 */
std::string format_outputs(const Outputs& outputs);

/**
 * @brief Reads `format_outputs` text back.
 *
 * @param text The file's text
 * @return The hashes, or an error naming the malformed line
 */
Result<Outputs> parse_outputs(std::string_view text);

/** @brief How two builds' outputs compare. */
struct Comparison {
    /** In both, with different hashes. */
    std::vector<std::string> differ;
    /** In only one of them. */
    std::vector<std::string> missing;
    [[nodiscard]] bool same() const { return differ.empty() && missing.empty(); }
};

/**
 * @brief Compares two builds' outputs.
 *
 * @param first One build's hashes
 * @param second The other's
 * @return The paths that differ or exist in one build only, sorted
 */
Comparison compare(const Outputs& first, const Outputs& second);

} // namespace cx::reproducible

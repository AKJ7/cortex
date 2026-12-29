/**
 * @file checks.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief `checks.toml`: on which platforms the versions of an index were built, and with what result.
 *
 * `cx index check --record` and `cx-registry` write it, the index's website shows it. Resolution never
 * reads it: a failed check marks a version, it doesn't remove it.
 */
#pragma once

#include "cx/registry/storage.hpp"
#include "cx/support/error.hpp"

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace cx::registry {

/** @brief The last check of one version on one platform. */
struct Check {
    std::string name;
    std::string version;
    /** `provision::host_platform()`'s name (`linux-x86_64`), or the `--target` triple. */
    std::string platform;
    bool ok = false;
    /** When it was checked (Unix seconds; RFC 3339 in the file). */
    std::int64_t checked = 0;

    friend bool operator==(const Check&, const Check&) = default;
};

/** The file's name inside an index. */
inline constexpr std::string_view kChecksFile = "checks.toml";

/**
 * @brief Reads a `checks.toml`.
 *
 * @param text Its text
 * @param source Names it in errors
 * @return The checks, or an error for one without a name, version, platform, result or time
 */
Result<std::vector<Check>> parse_checks(std::string_view text, std::string_view source);

/**
 * @brief Writes checks as a `checks.toml`, sorted by name, version and platform.
 *
 * @param checks The checks
 * @return The text
 */
std::string serialize_checks(std::vector<Check> checks);

/**
 * @brief The checks recorded in a local index.
 *
 * @param root The index directory
 * @return The checks, empty without a `checks.toml`
 */
Result<std::vector<Check>> load_checks(const std::filesystem::path& root);

/**
 * @brief The checks recorded in an index.
 *
 * @param storage The index's files
 * @return The checks, empty without a `checks.toml`
 */
Result<std::vector<Check>> load_checks(const Storage& storage);

/**
 * @brief Records a check in an index's `checks.toml`, replacing the version's last one on that platform.
 *
 * @param storage The index's files
 * @param check The result
 * @return Nothing, or an error when the file can't be read or written
 */
Result<void> record_check(Storage& storage, const Check& check);

/**
 * @brief Records a check in `<root>/checks.toml`, replacing the version's last one on that platform.
 *
 * @param root The index directory
 * @param check The result
 * @return Nothing, or an error when the file can't be read or written
 */
Result<void> record_check(const std::filesystem::path& root, const Check& check);

} // namespace cx::registry

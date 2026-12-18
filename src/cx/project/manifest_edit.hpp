#pragma once

#include "cx/support/error.hpp"

#include <optional>
#include <string>
#include <string_view>

namespace cx {

// Text-level edits of cx.toml that preserve comments and formatting.

/// Inserts or replaces `name = <inline_value>` in `[section]`, creating the section if needed.
Result<std::string> upsert_dependency(std::string_view manifest, std::string_view section, std::string_view name,
                                      std::string_view inline_value);

/// Removes the single-line entry `name = ...` from `[section]`.
/// Fails if the entry is not found.
Result<std::string> remove_dependency(std::string_view manifest, std::string_view section, std::string_view name);

/// Inserts or replaces `key = <inline_value>` in `[section]` of any TOML text, creating
/// the section if needed. (`key` is written quoted if it is not a bare key.)
Result<std::string> upsert_entry(std::string_view text, std::string_view section, std::string_view key,
                                 std::string_view inline_value);

/// Removes `key = ...` from `[section]`. Returns nullopt if there is no such entry.
std::optional<std::string> remove_entry(std::string_view text, std::string_view section, std::string_view key);

/**
 * @brief Replaces the version requirement of a registry dependency, keeping everything else.
 *
 * The dependency may be written as `name = "<req>"`, as an inline table with
 * `version = "<req>"`, or as a `[<section>.<name>]` table. Only the string is replaced, so
 * comments, the other keys and the line's layout stay.
 *
 * @param manifest The cx.toml text
 * @param section The table the dependency is in (`dependencies`, `workspace.dependencies`, ...)
 * @param name The dependency
 * @param requirement The new requirement, unquoted
 * @return The new text, or an error when the dependency or its requirement isn't found
 */
Result<std::string> set_dependency_requirement(std::string_view manifest, std::string_view section,
                                               std::string_view name, std::string_view requirement);

} // namespace cx

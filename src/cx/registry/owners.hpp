/**
 * @file owners.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Package owners, users and teams of `cx-registry`, and its audit log.
 *
 * The files live in `<ROOT>/.cx-registry/`, which is never served:
 *
 *   users.toml   `[[user]] name = "alice"` and `[[team]] name = "infra" members = [...]`
 *   owners.toml  `[owners] <package> = ["alice", "team:infra"]`
 *   scopes.toml  `[scopes] <scope> = ["team:acme"]`: who may publish `<scope>/<name>` packages
 *   log.toml     one `[[event]]` per publish, yank and owner change, appended
 *
 * A token with a `user` may publish and yank only the packages that user owns,
 * directly or through a team; the first publish of a package makes its user the only
 * owner. A scope's owners own every package in it, and only they can publish a new one; the
 * administrator creates scopes. Tokens without a user work as before (their scopes and package globs only).
 */
#pragma once

#include "cx/support/error.hpp"

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cx::registry::owners {

/** @brief A team: a name for several users, usable as an owner (`team:<name>`). */
struct Team {
    std::string name;
    std::vector<std::string> members;
};

/** @brief The contents of `users.toml`. */
struct Users {
    std::vector<std::string> users;
    std::vector<Team> teams;

    [[nodiscard]] bool has_user(std::string_view name) const;
    [[nodiscard]] const Team* find_team(std::string_view name) const;
};

/** Package -> its owners: user names and `team:<name>`, sorted. */
using Owners = std::map<std::string, std::vector<std::string>, std::less<>>;

/**
 * @brief Reads `users.toml`.
 *
 * @param text The file's text
 * @param origin Names it in errors
 * @return The users and teams, or an error for unknown keys, invalid names or a team
 *         member who isn't a user
 */
Result<Users> parse_users(std::string_view text, std::string_view origin);

/**
 * @brief Writes `users.toml`, sorted.
 *
 * @param users The users and teams
 * @return The file's text
 */
std::string format_users(const Users& users);

/**
 * @brief Reads `owners.toml`.
 *
 * @param text The file's text
 * @param origin Names it in errors
 * @return Package -> owners, or an error for a malformed file
 */
Result<Owners> parse_owners(std::string_view text, std::string_view origin);

/**
 * @brief Writes `owners.toml`, sorted.
 *
 * @param owners Package -> owners
 * @return The file's text
 */
std::string format_owners(const Owners& owners);

/**
 * @brief Reads the file `users.toml`.
 *
 * @param file Its path
 * @return The users and teams, none if the file doesn't exist, or an error for a malformed file
 */
Result<Users> load_users(const std::filesystem::path& file);

/**
 * @brief Reads the file `owners.toml`.
 *
 * @param file Its path
 * @return Package -> owners, none if the file doesn't exist, or an error for a malformed file
 */
Result<Owners> load_owners(const std::filesystem::path& file);

/**
 * @brief Reads the file `scopes.toml`.
 *
 * @param file Its path
 * @return Scope -> owners, none if the file doesn't exist, or an error for a malformed file
 */
Result<Owners> load_scopes(const std::filesystem::path& file);

/**
 * @brief Whether a user owns a package, directly or through a team.
 *
 * @param owners Package -> owners
 * @param users The users and teams
 * @param package The package
 * @param user The user
 * @return True if `user` is an owner
 */
bool owns(const Owners& owners, const Users& users, std::string_view package, std::string_view user);

/**
 * @brief Reads `scopes.toml`: scope -> its owners, as in `owners.toml`.
 *
 * @param text The file's text
 * @param origin Names it in errors
 * @return The scopes, or an error for a malformed file
 */
Result<Owners> parse_scopes(std::string_view text, std::string_view origin);

/**
 * @brief Writes `scopes.toml`, sorted.
 *
 * @param scopes The scopes and their owners
 * @return The file's text
 */
std::string format_scopes(const Owners& scopes);

/**
 * @brief Everyone who owns a package: its own owners and, for `<scope>/<name>`, the scope's.
 *
 * @param owners The packages' owners
 * @param scopes The scopes' owners
 * @param package The package
 * @return The owners, sorted, each once
 */
std::vector<std::string> all_owners(const Owners& owners, const Owners& scopes, std::string_view package);

/**
 * @brief Checks that an owner names a user or a team that exists.
 *
 * @param users The users and teams
 * @param owner "alice" or "team:infra"
 * @return Nothing, or an error that says how to create it
 */
Result<void> check_owner(const Users& users, std::string_view owner);

/**
 * @brief Reads an API body: `owners = ["alice", "team:infra"]`.
 *
 * @param text The body
 * @param allow_empty Whether no owners is an answer (GET) rather than a mistake (PUT, DELETE)
 * @return The owners, or an error for a malformed body or an empty list
 */
Result<std::vector<std::string>> parse_owner_list(std::string_view text, bool allow_empty = false);

/**
 * @brief Writes an API body: `owners = [...]`.
 *
 * @param list The owners
 * @return The body
 */
std::string format_owner_list(const std::vector<std::string>& list);

/** @brief One audit log entry. */
struct Event {
    /** "publish", "yank", "unyank", "owner-add", "owner-remove", "scope-add", "scope-remove", "user-add". */
    std::string action;
    std::string package;
    /** The version (publish, yank), or the owners added or removed. */
    std::string detail;
    /** Who did it: a user, or empty for a token without one (and the administrator). */
    std::string user;
    /** The token's name, or "cx-registry" for the administrator's commands. */
    std::string token;
    /** Publishing: the bytes stored, archive and prebuilt binaries. Not in entries from before cx 1.7. */
    std::optional<std::uint64_t> size = std::nullopt;
    /** When it happened, in Unix seconds, for events read back; log() uses the current time. */
    std::int64_t time = 0;
};

/**
 * @brief Reads `log.toml`.
 *
 * @param text The file's text
 * @param origin Names it in errors
 * @return The events, oldest first, or an error for a malformed file
 */
Result<std::vector<Event>> parse_log(std::string_view text, std::string_view origin);

/**
 * @brief Appends an event to `<ROOT>/.cx-registry/log.toml`, with the current UTC time.
 *
 * @param file The log file
 * @param event What happened
 * @return Nothing, or an error if the file can't be written
 */
Result<void> log(const std::filesystem::path& file, const Event& event);

/**
 * @brief The `[[event]]` block of a log entry.
 *
 * @param event What happened
 * @param time When, as an RFC 3339 UTC time
 * @return The TOML text
 */
std::string format_event(const Event& event, std::string_view time);

} // namespace cx::registry::owners

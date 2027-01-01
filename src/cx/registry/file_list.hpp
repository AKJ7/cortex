/**
 * @file file_list.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief `files.toml`: the signed list of a registry's files, which shows that none of them is an old copy.
 *
 * A file's own signature says who wrote it, not when, nor that nothing replaced it since. The list names every
 * signed file with its SHA-256, when the list was made and, if the registry renews it, when it expires. cx
 * refuses a file that isn't the listed one, a list that has expired, and one older than it has seen.
 */
#pragma once

#include "cx/formats/signing.hpp"
#include "cx/registry/storage.hpp"
#include "cx/support/error.hpp"

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cx::registry {

/** The list's name in the index. */
inline constexpr std::string_view kFileList = "files.toml";

/** @brief What `files.toml` says. */
struct FileList {
    /** When it was made (Unix seconds). */
    std::int64_t created = 0;
    /** When cx stops trusting it (Unix seconds); none: never. */
    std::optional<std::int64_t> expires = std::nullopt;
    /** Every signed file of the index, by its path, with the "sha256:<hex>" of its bytes. */
    std::map<std::string, std::string, std::less<>> files = {};

    bool operator==(const FileList&) const = default;
};

/**
 * @brief Reads a `files.toml`.
 *
 * @param text Its text
 * @param source Names it in errors
 * @return The list, or an error if it is malformed
 */
Result<FileList> parse_file_list(std::string_view text, std::string_view source);

/**
 * @brief Writes a list as `files.toml`.
 *
 * @param list The list
 * @return The text, which parse_file_list() reads back unchanged
 */
std::string serialize_file_list(const FileList& list);

/**
 * @brief Writes and signs a new list of the given files.
 *
 * @param storage The index's files
 * @param keys The files to list
 * @param key The key to sign it with
 * @param now When it is made (Unix seconds)
 * @param validity How long it is valid, in seconds; none: forever
 * @return Nothing, or an error if a file can't be read or written
 */
Result<void> write_file_list(Storage& storage, const std::vector<std::string>& keys, const signing::SecretKey& key,
                             std::int64_t now, std::optional<std::int64_t> validity);

/**
 * @brief Brings an index's list up to date with files that were just signed, and signs it again.
 *
 * The list stays valid for as long as before. An index without a list doesn't get one.
 *
 * @param storage The index's files
 * @param changed The files that changed
 * @param key The key to sign it with
 * @param now When it is made (Unix seconds)
 * @return Nothing, or an error if the list isn't signed with `key`, or can't be read or written
 */
Result<void> update_file_list(Storage& storage, const std::vector<std::string>& changed, const signing::SecretKey& key,
                              std::int64_t now);

/**
 * @brief Replaces an index's list by a newer one.
 *
 * @param storage The index's files
 * @param list The list as load_file_list() returned it: its other files stay as they are
 * @param changed Files to read again
 * @param key The key to sign it with
 * @param now When it is made (Unix seconds); never earlier than a second after the old one
 * @param validity How long it is valid from then, in seconds; none: forever
 * @return Nothing, or an error if a file can't be read or written
 */
Result<void> replace_file_list(Storage& storage, FileList list, const std::vector<std::string>& changed,
                               const signing::SecretKey& key, std::int64_t now, std::optional<std::int64_t> validity);

/**
 * @brief Reads an index's list, if it has one that `key` signed.
 *
 * @param storage The index's files
 * @param key The secret key
 * @return The list, nullopt if there is none, or an error if it is malformed or signed with another key
 */
Result<std::optional<FileList>> load_file_list(const Storage& storage, const signing::SecretKey& key);

} // namespace cx::registry

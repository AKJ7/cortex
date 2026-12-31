/**
 * @file file_list.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Implementation of the signed list of a registry's files.
 */
#include "cx/registry/file_list.hpp"

#include "cx/formats/sha256.hpp"
#include "cx/formats/toml.hpp"
#include "cx/support/time.hpp"

#include <algorithm>
#include <format>
#include <utility>

namespace cx::registry {
namespace {

Result<void> store(Storage& storage, const FileList& list, const signing::SecretKey& key) {
    const std::string file{kFileList};
    const auto text = serialize_file_list(list);
    // The list last: until it is there, a reader finds the old one with a new signature and reads both again.
    return storage.write(file + ".sig", signing::sign(text, key)).and_then([&] { return storage.write(file, text); });
}

/// Puts the files' checksums into a list; one that is gone leaves it.
Result<void> add_files(const Storage& storage, const std::vector<std::string>& keys, FileList& list) {
    for (const auto& name : keys) {
        auto bytes = storage.read(name);
        if (!bytes) {
            return forward_error(bytes);
        }
        if (*bytes) {
            list.files.insert_or_assign(name, "sha256:" + sha256_hex(**bytes));
        } else {
            list.files.erase(name);
        }
    }
    return {};
}

} // namespace

Result<FileList> parse_file_list(std::string_view text, std::string_view source) {
    return toml::parse(text, source).and_then([&](const toml::Table& doc) -> Result<FileList> {
        FileList out;
        const auto seconds = [&](std::string_view key) -> Result<std::optional<std::int64_t>> {
            const auto* value = toml::find(doc, key);
            if (value == nullptr) {
                return std::optional<std::int64_t>{};
            }
            if (!value->is_string()) {
                return fail("`{}`: `{}` must be a time, such as \"2026-01-31T12:00:00Z\"", source, key);
            }
            return time::parse_rfc3339(value->as_string())
                .transform([](std::int64_t parsed) { return std::optional{parsed}; })
                .transform_error(context(std::format("`{}`: `{}`", source, key)));
        };
        auto created = seconds("created");
        auto expires = seconds("expires");
        if (!created || !expires) {
            return std::unexpected(!created ? created.error() : expires.error());
        }
        const auto* files = toml::find(doc, "files");
        if (!*created || files == nullptr || !files->is_table()) {
            return fail("`{}` needs `created` and a table `[files]`", source);
        }
        out.created = **created;
        out.expires = *expires;
        for (const auto& [name, checksum] : files->as_table()) {
            if (!checksum.is_string() || !checksum.as_string().starts_with("sha256:")) {
                return fail("`{}`: `{}` needs a `sha256:<hex>` checksum", source, name);
            }
            out.files.emplace(name, checksum.as_string());
        }
        return out;
    });
}

std::string serialize_file_list(const FileList& list) {
    std::string out = "# Every signed file of this index, so that cx notices an old copy of one. Written by "
                      "`cx index sign`.\n";
    out += std::format("created = {}\n", toml::quote(time::format_rfc3339(list.created)));
    if (list.expires) {
        out += std::format("expires = {}\n", toml::quote(time::format_rfc3339(*list.expires)));
    }
    out += "\n[files]\n";
    for (const auto& [name, checksum] : list.files) {
        out += std::format("{} = {}\n", toml::quote(name), toml::quote(checksum));
    }
    return out;
}

Result<void> write_file_list(Storage& storage, const std::vector<std::string>& keys, const signing::SecretKey& key,
                             std::int64_t now, std::optional<std::int64_t> validity) {
    FileList list;
    if (const auto old = load_file_list(storage, key); old && *old) {
        list.created = (*old)->created;
    }
    return replace_file_list(storage, std::move(list), keys, key, now, validity);
}

Result<void> update_file_list(Storage& storage, const std::vector<std::string>& changed, const signing::SecretKey& key,
                              std::int64_t now) {
    return load_file_list(storage, key).and_then([&](std::optional<FileList> list) -> Result<void> {
        if (!list) {
            return {};
        }
        const auto validity = list->expires.transform(
            [&](std::int64_t expires) { return std::max<std::int64_t>(expires - list->created, 0); });
        return replace_file_list(storage, std::move(*list), changed, key, now, validity);
    });
}

Result<void> replace_file_list(Storage& storage, FileList list, const std::vector<std::string>& changed,
                               const signing::SecretKey& key, std::int64_t now, std::optional<std::int64_t> validity) {
    // Later than the one it replaces, even within a second: that is how cx tells which is newer.
    list.created = std::max(now, list.created + 1);
    list.expires = validity.transform([&](std::int64_t v) { return list.created + v; });
    return add_files(storage, changed, list).and_then([&] { return store(storage, list, key); });
}

Result<std::optional<FileList>> load_file_list(const Storage& storage, const signing::SecretKey& key) {
    const std::string file{kFileList};
    auto text = storage.read(file);
    auto signature = storage.read(file + ".sig");
    if (!text || !signature) {
        return std::unexpected(!text ? text.error() : signature.error());
    }
    if (!*text) {
        return std::optional<FileList>{};
    }
    return signing::verify(**text, signature->value_or(""), {signing::public_key(key)}, file)
        .and_then([&] { return parse_file_list(**text, file); })
        .transform([](FileList list) { return std::optional{std::move(list)}; });
}

} // namespace cx::registry

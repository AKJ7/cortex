/**
 * @file storage.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Where a registry keeps its public files: package files, archives, signatures, `search.toml`.
 *
 * `cx-registry` reads and writes them only through `Storage`, so they can live somewhere other than its
 * disk. What the server keeps for itself (`.cx-registry/`: tokens, owners, the log) and `config.toml`
 * stay local files. A file is named by its key, the path in the index: `fm/t/fmt`.
 */
#pragma once

#include "cx/support/error.hpp"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cx::registry {

/**
 * @brief A registry's public files.
 *
 * Reads may run at the same time as each other and as a write; the server makes writes one at a time.
 */
class Storage {
public:
    Storage() = default;
    virtual ~Storage() = default;
    Storage(const Storage&) = delete;
    Storage& operator=(const Storage&) = delete;

    /**
     * @brief Reads a file.
     *
     * @param key Its key
     * @return The bytes, nullopt if there is no such file, or an error if it can't be read
     */
    [[nodiscard]] virtual Result<std::optional<std::string>> read(const std::string& key) const = 0;

    /**
     * @brief Writes a file, replacing it in one step: a reader sees the old bytes or the new ones.
     *
     * @param key Its key
     * @param bytes The contents
     * @return Nothing, or an error if it can't be written
     */
    virtual Result<void> write(const std::string& key, std::string_view bytes) = 0;

    /**
     * @brief The size of a file.
     *
     * @param key Its key
     * @return The bytes it has, nullopt if there is no such file, or an error if that can't be told
     */
    [[nodiscard]] virtual Result<std::optional<std::uint64_t>> size(const std::string& key) const = 0;

    /**
     * @brief Every file's key.
     *
     * @return The keys, sorted, without those in directories starting with a dot, or an error
     */
    [[nodiscard]] virtual Result<std::vector<std::string>> list() const = 0;
};

/** @brief The files of an index directory. */
class LocalStorage final : public Storage {
public:
    /** @param root The index directory */
    explicit LocalStorage(std::filesystem::path root) : root_(std::move(root)) {}

    [[nodiscard]] Result<std::optional<std::string>> read(const std::string& key) const override;
    Result<void> write(const std::string& key, std::string_view bytes) override;
    [[nodiscard]] Result<std::optional<std::uint64_t>> size(const std::string& key) const override;
    [[nodiscard]] Result<std::vector<std::string>> list() const override;

private:
    std::filesystem::path root_;
};

} // namespace cx::registry

/**
 * @file web.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief The web pages of `cx-registry`: the index's site, the source viewer, and download counts.
 *
 * The site is what `cx index site` writes, made from the registry's current contents. The source viewer
 * shows the files of a published archive as text. Every function may be called from any thread.
 */
#pragma once

#include "cx/registry/checks.hpp"
#include "cx/registry/index.hpp"
#include "cx/registry/site.hpp"
#include "cx/registry/storage.hpp"
#include "cx/support/error.hpp"

#include <chrono>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cx::registry {

/** @brief How often each version was downloaded: package -> version -> count. */
using DownloadCounts = std::map<std::string, std::map<std::string, std::uint64_t>>;

/**
 * @brief Reads `downloads.toml`: a table per package with a number per version.
 *
 * @param text The file's text
 * @param origin Names it in errors
 * @return The counts, or an error for a malformed file
 */
Result<DownloadCounts> parse_downloads(std::string_view text, std::string_view origin);

/**
 * @brief Writes `downloads.toml`, sorted.
 *
 * @param counts The counts
 * @return The file's text
 */
std::string format_downloads(const DownloadCounts& counts);

/**
 * @brief A registry's own address, from its config.toml.
 *
 * @param index The index
 * @return `https://cx.example.com` for an `api` of `https://cx.example.com/api`; empty when it is relative
 */
std::string public_address(const Index& index);

/**
 * @brief Decodes `%41` in a part of a URL's path.
 *
 * @param text One part, between two slashes
 * @return The text, or nullopt if it is malformed or no plain file name (`..`, a slash, a control character)
 */
std::optional<std::string> decode_path_part(std::string_view text);

/** @brief The pages and counts of one registry. */
class Web {
public:
    /** @brief A page, or where it is. */
    struct Page {
        std::string content_type;
        std::string body;
        /** Set: a redirect to this address, relative to the request's. */
        std::optional<std::string> location = std::nullopt;
    };

    /** @param data_dir The server's own directory; open() also reads what is there */
    explicit Web(std::filesystem::path data_dir) : data_dir_(std::move(data_dir)) {}

    /**
     * @brief Opens a registry's pages.
     *
     * @param data_dir The server's own directory (`.cx-registry`): counts, READMEs and unpacked sources
     * @param packages The packages there are now
     * @param index The index, for archives' places and the public address
     * @return The pages, or an error if `downloads.toml` is malformed
     */
    static Result<std::unique_ptr<Web>> open(std::filesystem::path data_dir, const std::vector<SitePackage>& packages,
                                             const Index& index);

    /**
     * @brief The page at a path.
     *
     * @param target The request's path
     * @param storage The registry's files
     * @param index The index
     * @return The page, nullopt if there is none there, or an error if the registry can't be read
     */
    Result<std::optional<Page>> page(std::string_view target, const Storage& storage, const Index& index);

    /** @brief Links the start page to the visitor's account from now on. */
    void link_accounts() { accounts_ = true; }

    /** @brief Makes the pages again before they are shown next: a version was published, yanked or restored. */
    void changed();

    /**
     * @brief Counts downloads of a version's archive from now on.
     *
     * @param name The package
     * @param version The version's entry
     * @param index The index
     */
    void add_version(const std::string& name, const IndexVersion& version, const Index& index);

    /**
     * @brief Keeps the README of a package's newest version for its page.
     *
     * @param name The package
     * @param text The README, or nullopt if it has none (an older one goes away)
     */
    void set_readme(const std::string& name, const std::optional<std::string>& text);

    /**
     * @brief Counts a download, if the file is a version's archive.
     *
     * @param key The file's key in the storage
     */
    void count_download(const std::string& key);

    /** @brief Writes counts that aren't on disk yet, at most once a second. */
    void flush_downloads();

    /** @return The counts so far */
    [[nodiscard]] DownloadCounts downloads() const;

private:
    using Clock = std::chrono::steady_clock;

    Result<std::shared_ptr<const std::map<std::string, std::string>>> pages(const Storage& storage, const Index& index);
    Result<std::optional<Page>> source(std::span<const std::string> parts, bool directory, const Storage& storage,
                                       const Index& index);

    std::filesystem::path data_dir_;
    bool accounts_ = false;

    mutable std::mutex count_lock_;
    std::map<std::string, std::pair<std::string, std::string>> archives_ = {}; // key -> package, version
    DownloadCounts counts_ = {};
    bool unwritten_ = false;
    Clock::time_point written_ = {};

    std::mutex page_lock_;
    std::shared_ptr<const std::map<std::string, std::string>> pages_ = nullptr;
    bool stale_ = true;
    Clock::time_point rendered_ = {};

    std::mutex source_lock_;
    std::deque<std::string> unpacked_ = {}; // directories in `.cx-registry/source/`, oldest first
};

} // namespace cx::registry

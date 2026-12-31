/**
 * @file site.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief The website of an index: a page per package, `index.json` and an Atom feed.
 *
 * Plain files made from the index alone, which `cx index site` writes and `cx-registry` serves. The pages
 * work without JavaScript; the search box needs it. Everything from the index is escaped: packages of a
 * registry are written by anyone who may publish.
 */
#pragma once

#include "cx/registry/checks.hpp"
#include "cx/registry/index.hpp"
#include "cx/registry/storage.hpp"
#include "cx/support/error.hpp"

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cx::registry {

/** @brief A package as its page shows it. */
struct SitePackage {
    std::string name;
    /** Every version, oldest first. */
    std::vector<IndexVersion> versions;
    /** The text of its README, shown as it is. */
    std::optional<std::string> readme = std::nullopt;
    /** Downloads of all its versions, if the registry counts them. */
    std::optional<std::uint64_t> downloads = std::nullopt;
};

/** @brief A known vulnerability, as the page of its package shows it. */
struct SiteAdvisory {
    std::string package;
    std::string id;
    std::string title;
    std::optional<std::string> url = std::nullopt;
    /** The versions in the index that have it. */
    std::vector<std::string> versions = {};
};

/** @brief What a site is made from. */
struct Site {
    std::vector<SitePackage> packages;
    std::vector<Check> checks = {};
    std::vector<SiteAdvisory> advisories = {};
    /** The site's own address without a final slash, for the feed's links; empty leaves them relative. */
    std::string base_url = {};
    std::string title = "cx packages";
    /** Package pages link their versions' sources below `source/` (`cx-registry`'s viewer). */
    bool source_links = false;
    /** The start page links to `account` (`cx-registry` with accounts). */
    bool account_link = false;
};

/**
 * @brief Reads every package file of a local index.
 *
 * @param root The index directory
 * @return The packages with their versions, sorted by name, or an error for a package file that doesn't parse
 */
Result<std::vector<SitePackage>> collect_packages(const std::filesystem::path& root);

/**
 * @brief Reads every package file of an index.
 *
 * @param storage The index's files
 * @return The packages with their versions, sorted by name, or an error for a package file that doesn't parse
 */
Result<std::vector<SitePackage>> collect_packages(const Storage& storage);

/**
 * @brief The text of a package's README.
 *
 * @param dir The package's directory
 * @return The text of `README` or `README.*`, or nullopt if there is none or it is too large to show
 */
std::optional<std::string> find_readme(const std::filesystem::path& dir);

/**
 * @brief Text for an HTML page or attribute.
 *
 * @param text Any text
 * @return It with `&`, `<`, `>` and quotes escaped
 */
std::string escape_html(std::string_view text);

/**
 * @brief Renders the site.
 *
 * @param site The packages and settings
 * @return The files: `index.html`, `style.css`, `index.json`, `feed.xml` and `packages/<name>/index.html`,
 *         by path; the same input gives the same bytes
 */
std::map<std::string, std::string> render_site(const Site& site);

/**
 * @brief A page in the site's style.
 *
 * @param title The page's title (escaped here)
 * @param root The relative path back to the site's root (`../../`), or empty
 * @param body The page's HTML
 * @return The document
 */
std::string site_page(const std::string& title, const std::string& root, const std::string& body);

} // namespace cx::registry

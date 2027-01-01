#pragma once

// `cx search`. Static index files are keyed by name, so a registry is
// searched through a list of its packages: `<index>/search.toml`, which `cx publish`,
// `cx yank`, `cx-registry` and `cx index search` keep up to date, or `cx-registry`'s
// `GET <api>/v1/search?q=...&limit=...`, which answers in the same format:
//
//   [[package]]
//   name = "fmt"
//   version = "11.1.4"
//   description = "A modern formatting library"

#include "cx/registry/index.hpp"
#include "cx/registry/storage.hpp"
#include "cx/support/error.hpp"

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cx::registry {

struct SearchEntry {
    std::string name;
    std::string version; // the newest version (see search_entry())
    std::string description = {};

    friend bool operator==(const SearchEntry&, const SearchEntry&) = default;
};

/// A package's entry: its newest version that isn't yanked or a pre-release (else the
/// newest that isn't yanked), with that version's description. nullopt if every
/// version is yanked.
std::optional<SearchEntry> search_entry(const std::string& name, const std::vector<IndexVersion>& versions);

/// Reads a `search.toml` (or a search API answer). `source` names it in errors.
Result<std::vector<SearchEntry>> parse_search_file(std::string_view text, std::string_view source);

/// Writes entries as a `search.toml`, sorted by name.
std::string serialize_search_file(std::vector<SearchEntry> entries);

/// The entries matching `query` (case-insensitive; `-` and `_` are the same), best
/// first: the exact name, then names starting with it, names containing it, and
/// descriptions containing it; by name within each group. At most `limit`.
std::vector<SearchEntry> rank(const std::vector<SearchEntry>& entries, std::string_view query, std::size_t limit);

/// The entries of every package file in a local index directory.
Result<std::vector<SearchEntry>> collect_search_entries(const Storage& storage);

/// Updates `<root>/search.toml` for one package after its index file changed (its
/// entry is replaced, or removed when every version is yanked). Creates the file if
/// needed, from every package in the index.
Result<void> update_search_file(const std::filesystem::path& root, const std::string& name);
Result<void> update_search_file(Storage& storage, const std::string& name);

/// Writes `<root>/search.toml` from every package in the index; returns how many it lists.
Result<std::size_t> rebuild_search_file(const std::filesystem::path& root);
Result<std::size_t> rebuild_search_file(Storage& storage);

/// The search file's name inside an index.
inline constexpr std::string_view kSearchFile = "search.toml";

/// `cx search`: the packages of a registry matching `query`, best first, through its
/// search API (`api` in its config.toml), else its `search.toml`. Fails, saying so, for
/// a registry with neither.
Result<std::vector<SearchEntry>> search(Index& index, std::string_view query, std::size_t limit);

/// Percent-encodes a query-string value.
std::string url_encode(std::string_view text);

} // namespace cx::registry

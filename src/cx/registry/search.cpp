#include "cx/registry/search.hpp"

#include "cx/fetch/http.hpp"
#include "cx/formats/toml.hpp"
#include "cx/project/manifest.hpp"
#include "cx/support/fs.hpp"

#include <algorithm>
#include <cctype>
#include <format>
#include <system_error>
#include <utility>

namespace cx::registry {

namespace {

/// Lower-cased, with `-` as `_`, so `nlohmann-json` finds `nlohmann_json`.
std::string normalize(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (const char c : text) {
        out += c == '-' ? '_' : static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

} // namespace

std::optional<SearchEntry> search_entry(const std::string& name, const std::vector<IndexVersion>& versions) {
    const IndexVersion* best = nullptr;
    for (const auto& v : versions) {
        if (v.yanked) {
            continue;
        }
        // A release beats any pre-release; otherwise the newer one wins.
        if (best == nullptr || (best->version.is_prerelease() && !v.version.is_prerelease()) ||
            (best->version.is_prerelease() == v.version.is_prerelease() && best->version < v.version)) {
            best = &v;
        }
    }
    if (best == nullptr) {
        return std::nullopt;
    }
    return SearchEntry{
        .name = name, .version = best->version.to_string(), .description = best->description.value_or("")};
}

Result<std::vector<SearchEntry>> parse_search_file(std::string_view text, std::string_view source) {
    return toml::parse(text, source).and_then([&](const toml::Table& doc) -> Result<std::vector<SearchEntry>> {
        std::vector<SearchEntry> out;
        const auto* packages = toml::find(doc, "package");
        if (packages == nullptr) {
            return out;
        }
        if (!packages->is_array()) {
            return fail("`{}`: `package` must be an array of tables (`[[package]]`)", source);
        }
        for (const auto& item : packages->as_array()) {
            const auto get = [&](std::string_view key) -> std::optional<std::string> {
                const auto* value = item.is_table() ? item.find(key) : nullptr;
                return value != nullptr && value->is_string() ? std::optional{value->as_string()} : std::nullopt;
            };
            const auto name = get("name");
            const auto version = get("version");
            if (!name || !version) {
                return fail("`{}`: every `[[package]]` needs a `name` and a `version`", source);
            }
            out.push_back({.name = *name, .version = *version, .description = get("description").value_or("")});
        }
        return out;
    });
}

std::string serialize_search_file(std::vector<SearchEntry> entries) {
    std::ranges::sort(entries, {}, &SearchEntry::name);
    std::string out = "# The packages in this index, for `cx search`. Written by cx; regenerate it with "
                      "`cx index search`.\n";
    for (const auto& e : entries) {
        out += std::format("\n[[package]]\nname = {}\nversion = {}\n", toml::quote(e.name), toml::quote(e.version));
        if (!e.description.empty()) {
            out += std::format("description = {}\n", toml::quote(e.description));
        }
    }
    return out;
}

std::vector<SearchEntry> rank(const std::vector<SearchEntry>& entries, std::string_view query, std::size_t limit) {
    const auto q = normalize(query);
    std::vector<std::pair<int, const SearchEntry*>> scored;
    for (const auto& e : entries) {
        const auto name = normalize(e.name);
        int score = -1;
        if (name == q) {
            score = 0;
        } else if (name.starts_with(q)) {
            score = 1;
        } else if (name.find(q) != std::string::npos) {
            score = 2;
        } else if (normalize(e.description).find(q) != std::string::npos) {
            score = 3;
        }
        if (score >= 0) {
            scored.emplace_back(score, &e);
        }
    }
    std::ranges::sort(scored, [](const auto& a, const auto& b) {
        return a.first != b.first ? a.first < b.first : a.second->name < b.second->name;
    });
    std::vector<SearchEntry> out;
    for (const auto& [_, e] : scored) {
        if (out.size() == limit) {
            break;
        }
        out.push_back(*e);
    }
    return out;
}

Result<std::vector<SearchEntry>> collect_search_entries(const std::filesystem::path& root) {
    constexpr std::string_view kScopes = "scopes/";
    std::vector<SearchEntry> out;
    std::error_code ec;
    std::filesystem::recursive_directory_iterator it{root, ec};
    for (; !ec && it != std::filesystem::recursive_directory_iterator{}; it.increment(ec)) {
        const auto filename = it->path().filename().string();
        if (it->is_directory(ec)) {
            if (filename.starts_with('.')) {
                it.disable_recursion_pending();
            }
            continue;
        }
        // Package files are exactly where index_path() puts them ("fm/t/fmt"); that tells
        // them apart from config.toml, archives, overlays and signatures.
        if (!is_valid_name(filename)) {
            continue;
        }
        auto rel = fs::relative(it->path(), root);
        if (!rel) {
            continue;
        }
        const auto relative = rel->generic_string();
        const auto name =
            relative.starts_with(kScopes) ? relative.substr(kScopes.size()) : filename; // "scopes/acme/zlib"
        if (!is_valid_package_name(name) || relative != index_path(name)) {
            continue;
        }
        auto parsed = fs::read_file(it->path()).and_then([&](const std::string& text) {
            return parse_index_file(text, name, it->path().string());
        });
        if (!parsed) {
            return forward_error(parsed);
        }
        if (auto entry = search_entry(name, *parsed)) {
            out.push_back(std::move(*entry));
        }
    }
    if (ec) {
        return fail("could not list `{}`: {}", root.string(), ec.message());
    }
    std::ranges::sort(out, {}, &SearchEntry::name);
    return out;
}

Result<void> update_search_file(const std::filesystem::path& root, const std::string& name) {
    const auto file = root / kSearchFile;
    if (!fs::exists(file)) {
        return rebuild_search_file(root).transform([](std::size_t) {});
    }
    auto entries =
        fs::read_file(file).and_then([&](const std::string& text) { return parse_search_file(text, file.string()); });
    if (!entries) {
        return forward_error(entries);
    }
    std::erase_if(*entries, [&](const SearchEntry& e) { return e.name == name; });
    auto versions = fs::read_file(root / index_path(name)).and_then([&](const std::string& text) {
        return parse_index_file(text, name, (root / index_path(name)).string());
    });
    if (!versions) {
        return forward_error(versions);
    }
    if (auto entry = search_entry(name, *versions)) {
        entries->push_back(std::move(*entry));
    }
    return fs::write_if_changed(file, serialize_search_file(std::move(*entries))).transform([](bool) {});
}

std::string url_encode(std::string_view text) {
    std::string out;
    for (const char c : text) {
        const auto u = static_cast<unsigned char>(c);
        if (std::isalnum(u) != 0 || c == '-' || c == '_' || c == '.' || c == '~') {
            out += c;
        } else {
            out += std::format("%{:02X}", u);
        }
    }
    return out;
}

Result<std::vector<SearchEntry>> search(Index& index, std::string_view query, std::size_t limit) {
    if (index.vendored()) {
        return fail("the registry at `{}` comes from vendored sources, which can't be searched", index.url());
    }
    if (index.api() && !http::offline()) {
        const auto url = std::format("{}/v1/search?q={}&limit={}", *index.api(), url_encode(query), limit);
        return index.api_request(url)
            .and_then([&](const http::Request& request) { return http::get(request); })
            .and_then([&](const http::Response& response) -> Result<std::vector<SearchEntry>> {
                if (response.status == 404) {
                    return fail("the registry at `{}` has no search API (`{}` answered 404); it may be an older "
                                "cx-registry",
                                index.url(), url);
                }
                if (!response.ok()) {
                    return std::unexpected(index.status_error(response.status, url));
                }
                // The server ranked them already; rank again so every source orders alike.
                return parse_search_file(response.body, url).transform([&](const std::vector<SearchEntry>& found) {
                    return rank(found, query, limit);
                });
            });
    }
    return index.load_file(std::string{kSearchFile})
        .and_then([&](const std::optional<std::string>& text) -> Result<std::vector<SearchEntry>> {
            if (!text) {
                return fail("the registry at `{}` doesn't support search: it has no `api` and no `{}`; its "
                            "maintainers can add one with `cx index search <DIR>`",
                            index.url(), kSearchFile);
            }
            return parse_search_file(*text, std::format("{}/{}", index.url(), kSearchFile))
                .transform([&](const std::vector<SearchEntry>& all) { return rank(all, query, limit); });
        });
}

Result<std::size_t> rebuild_search_file(const std::filesystem::path& root) {
    return collect_search_entries(root).and_then([&](std::vector<SearchEntry> entries) {
        const auto count = entries.size();
        return fs::write_if_changed(root / kSearchFile, serialize_search_file(std::move(entries))).transform([&](bool) {
            return count;
        });
    });
}

} // namespace cx::registry

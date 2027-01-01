/**
 * @file outside.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Listing the packages of Conan, vcpkg and xmake.
 */
#include "cx/registry/outside.hpp"

#include "cx/formats/toml.hpp"
#include "cx/project/importer.hpp"
#include "cx/project/manifest.hpp"
#include "cx/registry/index_import.hpp"
#include "cx/support/fs.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <format>
#include <ranges>
#include <set>
#include <system_error>
#include <tuple>
#include <utility>

namespace cx::registry {
namespace {

using std::filesystem::path;

constexpr std::size_t kMaxDescription = 240;
constexpr std::array<std::string_view, 3> kManagers{"conan", "vcpkg", "xmake"};

std::string lower(std::string_view text) {
    std::string out{text};
    std::ranges::transform(out, out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

/// A name without what the package managers spell differently: `nlohmann_json` is `nlohmann-json`.
std::string plain_name(std::string_view name) {
    auto out = lower(name);
    std::erase_if(out, [](unsigned char c) { return std::isalnum(c) == 0; });
    return out;
}

/// `https://www.GitHub.com/fmtlib/fmt.git/` as `github.com/fmtlib/fmt`; empty for what identifies nothing.
std::string address(std::string_view url) {
    if (!is_web_link(url)) {
        return {};
    }
    const auto repository = repository_of(url);
    auto out = lower(repository ? std::string_view{*repository} : url);
    out.erase(0, out.find("://") + 3);
    if (out.starts_with("www.")) {
        out.erase(0, 4);
    }
    out.erase(std::min(out.find_first_of("?#$"), out.size()));
    while (out.ends_with('/')) {
        out.pop_back();
    }
    return out;
}

/// Names and versions end up in commands people paste into a shell.
bool is_plain(std::string_view text) {
    return !text.empty() && text.size() <= 100 && text.front() != '-' && std::ranges::all_of(text, [](unsigned char c) {
        return c < 0x80 && (std::isalnum(c) != 0 || c == '.' || c == '_' || c == '+' || c == '-');
    });
}

/// A description on one line, cut at a word.
std::string one_line(std::string_view text) {
    std::string out;
    for (const char c : text) {
        const bool space = static_cast<unsigned char>(c) <= 0x20;
        if (!space) {
            out += c;
        } else if (!out.empty() && out.back() != ' ') {
            out += ' ';
        }
    }
    if (out.size() > kMaxDescription) {
        const auto cut = out.rfind(' ', kMaxDescription);
        // Without a space, cut before a UTF-8 character, not in it.
        auto end = cut == std::string::npos ? kMaxDescription : cut;
        while (cut == std::string::npos && end > 0 && (static_cast<unsigned char>(out[end]) & 0xC0U) == 0x80U) {
            --end;
        }
        out.resize(end);
        out += "…";
    }
    while (out.ends_with(' ')) {
        out.pop_back();
    }
    return out;
}

/// What adds the package to a project.
std::string how_to_add(std::string_view manager, const std::string& name, const std::string& version) {
    // cx's names start with a letter: `7zip` becomes `lib7zip`.
    const bool letter = std::isalpha(static_cast<unsigned char>(name.front())) != 0;
    const auto own = importer::package_name(letter ? name : "lib" + name).value_or("package");
    if (manager == "vcpkg") {
        return own == name ? std::format("cx add {} --vcpkg", name)
                           : std::format("{} = {{ vcpkg = \"{}\" }}", own, name);
    }
    if (manager == "conan") {
        return std::format("cx add {} --conan {}/{}", own, name, version);
    }
    return version.empty() ? std::format("cx add {} --xmake {}", own, name)
                           : std::format("cx add {} --xmake \"{} {}\"", own, name, version);
}

std::string page_of(std::string_view manager, const std::string& name) {
    if (manager == "conan") {
        return "https://conan.io/center/recipes/" + name;
    }
    if (manager == "vcpkg") {
        return "https://vcpkg.io/en/package/" + name;
    }
    return std::format("https://github.com/xmake-io/xmake-repo/tree/master/packages/{}/{}", lower(name.substr(0, 1)),
                       name);
}

std::vector<path> subdirectories(const path& dir) {
    std::vector<path> out;
    std::error_code ec;
    for (auto it = std::filesystem::directory_iterator{dir, ec}; !ec && it != std::filesystem::directory_iterator{};
         it.increment(ec)) {
        if (fs::is_directory(it->path())) {
            out.push_back(it->path());
        }
    }
    std::ranges::sort(out);
    return out;
}

/// A package of one package manager, before the same libraries are put together.
struct Found {
    OutsideSource source;
    std::string description;
    std::string homepage;
    std::set<std::string> addresses;
};

std::vector<path> recipes_of(const path& dir, std::string_view manager) {
    if (manager == "conan") {
        return subdirectories(dir / "conan" / "recipes");
    }
    if (manager == "vcpkg") {
        return subdirectories(dir / "vcpkg" / "ports");
    }
    std::vector<path> out;
    for (const auto& letter : subdirectories(dir / "xmake" / "packages")) {
        // Not append_range(): libstdc++ 14 doesn't have it.
        const auto packages = subdirectories(letter);
        out.insert(out.end(), packages.begin(), packages.end());
    }
    return out;
}

std::vector<Found> find_packages(const path& dir, std::size_t& skipped) {
    std::vector<Found> out;
    for (const auto manager : kManagers) {
        const auto summarize = manager == "conan"   ? summarize_conan_recipe
                               : manager == "vcpkg" ? summarize_vcpkg_port
                                                    : summarize_xmake_package;
        for (const auto& recipe : recipes_of(dir, manager)) {
            auto read = summarize(recipe);
            if (!read || !is_plain(read->name)) {
                ++skipped;
                continue;
            }
            if (!is_plain(read->version)) {
                read->version.clear();
            }
            if (!read->library || (manager == "conan" && read->version.empty())) {
                continue;
            }
            Found found{.source = {.manager = std::string{manager},
                                   .name = read->name,
                                   .version = read->version,
                                   .url = page_of(manager, read->name),
                                   .add = how_to_add(manager, read->name, read->version)},
                        .description = one_line(read->description),
                        .homepage = {},
                        .addresses = {}};
            for (const auto& url : read->urls) {
                if (auto key = address(url); !key.empty()) {
                    found.addresses.insert(std::move(key));
                }
            }
            if (!read->urls.empty() && is_web_link(read->urls.front()) && !read->urls.front().contains('$')) {
                found.homepage = read->urls.front();
            }
            out.push_back(std::move(found));
        }
    }
    return out;
}

bool overlap(const std::set<std::string>& a, const std::set<std::string>& b) {
    return std::ranges::any_of(a, [&](const std::string& item) { return b.contains(item); });
}

/// `same.toml`: package of the index -> package manager -> its name there; empty for "none".
using Same = std::map<std::string, std::map<std::string, std::string>>;

Result<Same> load_same(const path& file) {
    Same out;
    if (!fs::exists(file)) {
        return out;
    }
    auto doc = fs::read_file(file).and_then([&](const std::string& text) { return toml::parse(text, file.string()); });
    if (!doc) {
        return forward_error(doc);
    }
    for (const auto& [name, names] : *doc) {
        if (!names.is_table()) {
            return fail("`{}`: `{}` must be a table with `conan`, `vcpkg` or `xmake`", file.string(), name);
        }
        for (const auto& [manager, there] : names.as_table()) {
            const bool none = there.is_bool() && !there.as_bool();
            if (!std::ranges::contains(kManagers, std::string_view{manager}) || (!there.is_string() && !none)) {
                return fail("`{}`: `{}.{}` isn't `conan`, `vcpkg` or `xmake` with a name or `false`", file.string(),
                            name, manager);
            }
            out[name][manager] = none ? "" : there.as_string();
        }
    }
    return out;
}

} // namespace

bool is_web_link(std::string_view url) {
    return (url.starts_with("https://") || url.starts_with("http://")) &&
           std::ranges::none_of(url, [](unsigned char c) { return c <= 0x20; });
}

std::optional<std::string> repository_of(std::string_view url) {
    const auto scheme = url.find("://");
    if (!is_web_link(url)) {
        return std::nullopt;
    }
    auto rest = url.substr(scheme + 3);
    if (rest.starts_with("www.")) {
        rest.remove_prefix(4);
    }
    const auto host = rest.substr(0, rest.find('/'));
    if (host != "github.com" && host != "gitlab.com" && host != "codeberg.org") {
        return std::nullopt;
    }
    std::string out{host};
    std::size_t parts = 0;
    for (const auto part : rest.substr(host.size()) | std::views::split('/')) {
        const std::string_view text{part.begin(), part.end()};
        if (text.empty()) {
            continue;
        }
        // GitLab's groups nest; `/-/` ends the project's path.
        if (text == "-" || (parts == 2 && host != "gitlab.com") || text == "uploads") {
            break;
        }
        if (!std::ranges::all_of(text, [](unsigned char c) {
                return c < 0x80 && (std::isalnum(c) != 0 || c == '.' || c == '_' || c == '-');
            })) {
            break;
        }
        out += std::format("/{}", text);
        ++parts;
    }
    if (parts < 2) {
        return std::nullopt;
    }
    if (out.ends_with(".git")) {
        out.resize(out.size() - 4);
    }
    return "https://" + out;
}

Result<Outside> load_outside(const path& dir, const std::map<std::string, std::vector<std::string>>& known) {
    auto same = load_same(dir / "same.toml");
    if (!same) {
        return forward_error(same);
    }
    Outside out;
    auto found = find_packages(dir, out.skipped);
    std::map<std::pair<std::string, std::string>, std::size_t> by_name; // manager and its name -> found
    std::map<std::string, std::vector<std::size_t>> by_plain;
    for (std::size_t i = 0; i < found.size(); ++i) {
        by_name[{found[i].source.manager, found[i].source.name}] = i;
        by_plain[plain_name(found[i].source.name)].push_back(i);
    }
    std::set<std::size_t> taken;
    for (const auto& [name, urls] : known) {
        std::set<std::string> addresses;
        for (const auto& url : urls) {
            if (auto key = address(url); !key.empty()) {
                addresses.insert(std::move(key));
            }
        }
        const auto told = same->find(name);
        std::map<std::string, std::size_t> chosen; // by package manager
        for (const auto i : by_plain[plain_name(name)]) {
            if (overlap(addresses, found[i].addresses)) {
                chosen.try_emplace(found[i].source.manager, i);
            }
        }
        if (told != same->end()) {
            for (const auto& [manager, there] : told->second) {
                chosen.erase(manager);
                if (const auto it = by_name.find({manager, there}); it != by_name.end()) {
                    chosen[manager] = it->second;
                } else if (!there.empty() && !recipes_of(dir, manager).empty()) {
                    out.notes.push_back(
                        std::format("same.toml: {} has no library `{}` (for `{}`)", manager, there, name));
                }
            }
        }
        for (const auto& [_, i] : chosen) {
            out.also[name].push_back(found[i].source);
            taken.insert(i);
        }
    }
    for (const auto& [name, _] : *same) {
        if (!known.contains(name)) {
            out.notes.push_back(std::format("same.toml: the index has no package `{}`", name));
        }
    }
    // The same name and an address in common: one library that several package managers have.
    for (const auto& [_, group] : by_plain) {
        std::vector<std::pair<OutsidePackage, std::set<std::string>>> libraries;
        for (const auto i : group) {
            if (taken.contains(i)) {
                continue;
            }
            auto& item = found[i];
            const auto it = std::ranges::find_if(
                libraries, [&](const auto& library) { return overlap(library.second, item.addresses); });
            if (it == libraries.end()) {
                libraries.emplace_back(OutsidePackage{.name = item.source.name,
                                                      .description = std::move(item.description),
                                                      .homepage = std::move(item.homepage),
                                                      .from = {std::move(item.source)}},
                                       std::move(item.addresses));
                continue;
            }
            if (it->first.description.empty()) {
                it->first.description = std::move(item.description);
            }
            it->first.from.push_back(std::move(item.source));
            it->second.merge(item.addresses);
        }
        for (auto& [library, addresses] : libraries) {
            out.packages.push_back(std::move(library));
        }
    }
    std::ranges::sort(out.packages, {}, [](const OutsidePackage& p) {
        return std::tuple{lower(p.name), p.from.front().manager, p.from.front().name};
    });
    return out;
}

} // namespace cx::registry

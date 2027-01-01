/**
 * @file web.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Rendering `cx-registry`'s pages and keeping its download counts.
 */
#include "cx/registry/web.hpp"

#include "cx/formats/toml.hpp"
#include "cx/project/manifest.hpp"
#include "cx/registry/publish.hpp"
#include "cx/registry/search.hpp"
#include "cx/support/fs.hpp"
#include "cx/support/term.hpp"

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <format>
#include <system_error>

namespace cx::registry {
namespace {

using std::filesystem::path;

/// Download counts alone don't make the pages again more often than this.
constexpr std::chrono::seconds kCountsAge{60};
/// How many unpacked archives the source viewer keeps.
constexpr std::size_t kMaxUnpacked = 16;
/// The largest file the source viewer shows.
constexpr std::uintmax_t kMaxShown = std::uintmax_t{1} << 20U;

std::string_view content_type(std::string_view key) {
    if (key.ends_with(".css")) {
        return "text/css; charset=utf-8";
    }
    if (key.ends_with(".json")) {
        return "application/json";
    }
    if (key.ends_with(".svg")) {
        return "image/svg+xml";
    }
    if (key.ends_with(".js")) {
        return "text/javascript; charset=utf-8";
    }
    return key.ends_with(".xml") ? "application/atom+xml; charset=utf-8" : "text/html; charset=utf-8";
}

std::string join(std::span<const std::string> parts) {
    std::string out;
    for (const auto& part : parts) {
        out += (out.empty() ? "" : "/") + part;
    }
    return out;
}

} // namespace

std::string public_address(const Index& index) {
    const auto api = index.api().value_or("");
    const bool http = api.starts_with("https://") || api.starts_with("http://");
    return http && api.ends_with("/api") ? api.substr(0, api.size() - 4) : std::string{};
}

Result<DownloadCounts> parse_downloads(std::string_view text, std::string_view origin) {
    return toml::parse(text, origin).and_then([&](const toml::Table& doc) -> Result<DownloadCounts> {
        DownloadCounts out;
        for (const auto& [name, versions] : doc) {
            if (!versions.is_table()) {
                return fail("in `{}`: `{}` must be a table of versions and their downloads", origin, name);
            }
            for (const auto& [version, count] : versions.as_table()) {
                if (!count.is_integer() || count.as_integer() < 0) {
                    return fail("in `{}`: the downloads of `{}` {} must be a number", origin, name, version);
                }
                out[name][version] = static_cast<std::uint64_t>(count.as_integer());
            }
        }
        return out;
    });
}

std::string format_downloads(const DownloadCounts& counts) {
    std::string out = "# Downloads of each version, counted by cx-registry.\n";
    for (const auto& [name, versions] : counts) {
        out += std::format("\n[{}]\n", toml::format_key(name));
        for (const auto& [version, count] : versions) {
            out += std::format("{} = {}\n", toml::quote(version), count);
        }
    }
    return out;
}

std::optional<std::string> decode_path_part(std::string_view text) {
    std::string out;
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] != '%') {
            out += text[i];
            continue;
        }
        unsigned byte = 0;
        const auto digits = text.substr(i + 1, 2);
        if (digits.size() != 2 ||
            std::from_chars(digits.data(), digits.data() + 2, byte, 16).ptr != digits.data() + 2) {
            return std::nullopt;
        }
        out += static_cast<char>(byte);
        i += 2;
    }
    const bool plain = std::ranges::none_of(
        out, [](char c) { return c == '/' || c == '\\' || c == ':' || static_cast<unsigned char>(c) < 0x20; });
    return plain && !out.empty() && out != "." && out != ".." ? std::optional{out} : std::nullopt;
}

Result<std::unique_ptr<Web>> Web::open(path data_dir, const std::vector<SitePackage>& packages, const Index& index) {
    const auto file = data_dir / "downloads.toml";
    auto counts = fs::exists(file) ? fs::read_file(file).and_then(
                                         [&](const std::string& text) { return parse_downloads(text, file.string()); })
                                   : Result<DownloadCounts>{DownloadCounts{}};
    if (!counts) {
        return forward_error(counts);
    }
    // Left by an earlier run, which knew their age; this one doesn't.
    (void)fs::remove_all(data_dir / "source");
    auto web = std::make_unique<Web>(std::move(data_dir));
    web->counts_ = std::move(*counts);
    for (const auto& package : packages) {
        for (const auto& version : package.versions) {
            web->add_version(package.name, version, index);
        }
    }
    return web;
}

void Web::add_version(const std::string& name, const IndexVersion& version, const Index& index) {
    if (const auto key = archive_key(index, name, version)) {
        const std::scoped_lock guard{count_lock_};
        archives_.emplace(*key, std::pair{name, version.version.to_string()});
    }
}

void Web::changed() {
    const std::scoped_lock guard{page_lock_};
    stale_ = true;
}

void Web::set_readme(const std::string& name, const std::optional<std::string>& text) {
    const auto file = data_dir_ / "readmes" / package_file_name(name);
    const auto written = text ? fs::write_file(file, *text) : fs::remove_file(file);
    if (!written && text) {
        term::warn(std::format("could not keep the README of `{}`: {}", name, written.error().message()));
    }
}

void Web::count_download(const std::string& key) {
    const std::scoped_lock guard{count_lock_};
    const auto it = archives_.find(key);
    if (it == archives_.end()) {
        return;
    }
    ++counts_[it->second.first][it->second.second];
    unwritten_ = true;
}

void Web::flush_downloads() {
    const std::scoped_lock guard{count_lock_};
    const auto now = Clock::now();
    if (!unwritten_ || now - written_ < std::chrono::seconds{1}) {
        return;
    }
    written_ = now;
    unwritten_ = false;
    if (auto written = fs::write_file(data_dir_ / "downloads.toml", format_downloads(counts_)); !written) {
        term::warn(std::format("could not write the download counts: {}", written.error().message()));
    }
}

DownloadCounts Web::downloads() const {
    const std::scoped_lock guard{count_lock_};
    return counts_;
}

Result<std::shared_ptr<const std::map<std::string, std::string>>> Web::pages(const Storage& storage,
                                                                             const Index& index) {
    // One request makes the pages, the others wait for them.
    const std::scoped_lock guard{page_lock_};
    if (pages_ && !stale_ && Clock::now() - rendered_ < kCountsAge) {
        return pages_;
    }
    auto packages = collect_packages(storage);
    if (!packages) {
        return forward_error(packages);
    }
    auto checks = load_checks(storage);
    if (!checks) {
        return forward_error(checks);
    }
    const auto counts = downloads();
    for (auto& package : *packages) {
        std::uint64_t total = 0;
        if (const auto it = counts.find(package.name); it != counts.end()) {
            for (const auto& [version, count] : it->second) {
                total += count;
            }
        }
        package.downloads = total;
        if (const auto readme = data_dir_ / "readmes" / package_file_name(package.name); fs::exists(readme)) {
            if (auto text = fs::read_file(readme)) {
                package.readme = std::move(*text);
            }
        }
    }
    pages_ = std::make_shared<const std::map<std::string, std::string>>(render_site({.packages = std::move(*packages),
                                                                                     .checks = std::move(*checks),
                                                                                     .base_url = public_address(index),
                                                                                     .source_links = true,
                                                                                     .account_link = accounts_}));
    stale_ = false;
    rendered_ = Clock::now();
    return pages_;
}

Result<std::optional<Web::Page>> Web::page(std::string_view target, const Storage& storage, const Index& index) {
    std::vector<std::string> parts;
    for (std::size_t at = 0; at < target.size();) {
        const auto slash = std::min(target.find('/', at), target.size());
        if (slash > at) {
            auto part = decode_path_part(target.substr(at, slash - at));
            if (!part) {
                return std::optional<Page>{};
            }
            parts.push_back(std::move(*part));
        }
        at = slash + 1;
    }
    const bool directory = target.ends_with('/');
    if (parts.size() >= 3 && parts[0] == "source") {
        return source(std::span{parts}.subspan(1), directory, storage, index);
    }
    const auto key = join(parts);
    const bool file = key == "index.html" || key == "style.css" || key == "site.js" || key == "logo.svg" ||
                      key == "index.json" || key == "feed.xml";
    if (!parts.empty() && parts[0] != "packages" && !file) {
        return std::optional<Page>{};
    }
    return pages(storage, index).transform([&](const auto& all) -> std::optional<Page> {
        const auto index_page = key.empty() ? std::string{"index.html"} : key + "/index.html";
        if (const auto it = all->find(key.empty() || directory ? index_page : key); it != all->end()) {
            return Page{.content_type = std::string{content_type(it->first)}, .body = it->second};
        }
        if (!directory && all->contains(index_page)) {
            // The page's links are relative to its directory.
            return Page{.content_type = {}, .body = {}, .location = parts.back() + "/"};
        }
        return std::nullopt;
    });
}

Result<std::optional<Web::Page>> Web::source(std::span<const std::string> parts, bool directory, const Storage& storage,
                                             const Index& index) {
    // <name>/<version>/<path...>; versions start with a digit, names with a letter.
    const bool scoped = parts.size() >= 3 && is_valid_name(parts[1]);
    const auto name = scoped ? parts[0] + "/" + parts[1] : parts[0];
    const auto& version = parts[scoped ? 2 : 1];
    const auto inside = parts.subspan(scoped ? 3 : 2);
    if (!is_valid_package_name(name)) {
        return std::optional<Page>{};
    }
    auto text = storage.read(index_path(name));
    if (!text) {
        return forward_error(text);
    }
    if (!*text) {
        return std::optional<Page>{};
    }
    auto versions = parse_index_file(**text, name, index_path(name));
    if (!versions) {
        return forward_error(versions);
    }
    const auto current = current_revisions(*versions);
    const auto entry =
        std::ranges::find_if(current, [&](const IndexVersion& v) { return v.version.to_string() == version; });
    if (entry == current.end()) {
        return std::optional<Page>{};
    }

    // One at a time: a directory in use must not be the one that makes room.
    const std::scoped_lock guard{source_lock_};
    const auto unpacked = std::format("{}-{}", package_file_name(name), version);
    const auto dir = data_dir_ / "source" / unpacked;
    if (const auto known = std::ranges::find(unpacked_, unpacked); known != unpacked_.end()) {
        unpacked_.erase(known);
        unpacked_.push_back(unpacked);
    } else {
        const auto key = archive_key(index, name, *entry);
        auto archive = key ? storage.read(*key) : Result<std::optional<std::string>>{std::nullopt};
        if (!archive) {
            return forward_error(archive);
        }
        if (!*archive) {
            return std::optional<Page>{}; // an upstream's archive, on its own server
        }
        if (auto done = unpack_archive(**archive, dir, *entry); !done) {
            (void)fs::remove_all(dir);
            return forward_error(done);
        }
        unpacked_.push_back(unpacked);
        if (unpacked_.size() > kMaxUnpacked) {
            (void)fs::remove_all(data_dir_ / "source" / unpacked_.front());
            unpacked_.pop_front();
        }
    }

    path file = dir;
    for (const auto& part : inside) {
        file /= part;
    }
    // Links in an archive stay inside it, so following them is fine.
    const bool is_directory = fs::is_directory(file);
    if (!is_directory && !fs::is_regular_file(file)) {
        return std::optional<Page>{};
    }
    if (is_directory != directory) {
        // Keep the links below relative to the right directory.
        return std::optional{
            Page{.content_type = {},
                 .body = {},
                 .location = is_directory ? url_encode(parts.back()) + "/" : "../" + url_encode(parts.back())}};
    }
    // The site's root, from this page's directory.
    std::string up;
    for (std::size_t i = 0; i < parts.size() + (directory ? 1 : 0); ++i) {
        up += "../";
    }
    const auto title = std::format("{} {}{}", name, version, inside.empty() ? "" : ": " + join(inside));
    std::string body =
        std::format("<p><a href=\"{}packages/{}/\">{}</a> {}</p>\n<h1>{}</h1>\n", up, escape_html(name),
                    escape_html(name), escape_html(version), inside.empty() ? "Source" : escape_html(join(inside)));
    if (is_directory) {
        std::vector<std::pair<bool, std::string>> entries; // is a file, name: directories first
        std::error_code ec;
        std::filesystem::directory_iterator it{file, ec};
        for (; !ec && it != std::filesystem::directory_iterator{}; it.increment(ec)) {
            entries.emplace_back(!fs::is_directory(it->path()), it->path().filename().string());
        }
        std::ranges::sort(entries);
        body += "<ul>\n";
        if (!inside.empty()) {
            body += "<li><a href=\"../\">..</a></li>\n";
        }
        for (const auto& [is_file, entry_name] : entries) {
            const std::string_view slash = is_file ? "" : "/";
            body += std::format("<li><a href=\"{}{}\">{}{}</a></li>\n", url_encode(entry_name), slash,
                                escape_html(entry_name), slash);
        }
        body += "</ul>\n";
    } else {
        std::error_code ec;
        const auto size = std::filesystem::file_size(file, ec);
        body += "<p><a href=\"./\">All files here</a></p>\n";
        auto content = !ec && size <= kMaxShown ? fs::read_file(file) : Result<std::string>{std::string{'\0'}};
        if (!content) {
            return forward_error(content);
        }
        if (content->contains('\0')) {
            body += std::format("<p class=\"dim\">{} bytes, not shown: a binary file, or a very large one.</p>\n",
                                ec ? 0 : size);
        } else {
            body += std::format("<pre>{}</pre>\n", escape_html(*content));
        }
    }
    return std::optional{Page{.content_type = "text/html; charset=utf-8", .body = site_page(title, up, body)}};
}

} // namespace cx::registry

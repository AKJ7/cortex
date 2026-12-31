/**
 * @file site.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Rendering an index's website.
 */
#include "cx/registry/site.hpp"

#include "cx/formats/json.hpp"
#include "cx/project/manifest.hpp"
#include "cx/registry/search.hpp"
#include "cx/support/fs.hpp"
#include "cx/support/time.hpp"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <format>
#include <ranges>
#include <set>
#include <string_view>
#include <utility>

namespace cx::registry {
namespace {

constexpr std::size_t kFeedEntries = 50;

constexpr std::string_view kStyle = R"css(:root { color-scheme: light dark; --line: light-dark(#d8dee4, #30363d);
  --dim: light-dark(#59636e, #9198a1); --link: light-dark(#0b5cad, #6cb2ff); --code: light-dark(#f3f5f7, #1c2128); }
body { font: 16px/1.5 system-ui, sans-serif; max-width: 60rem; margin: 0 auto; padding: 1.5rem 1rem 4rem; }
a { color: var(--link); text-decoration: none; }
a:hover { text-decoration: underline; }
h1 { margin: 0 0 .25rem; overflow-wrap: anywhere; }
h2 { margin: 2rem 0 .5rem; font-size: 1.2rem; }
input { font: inherit; width: 100%; box-sizing: border-box; padding: .5rem .75rem; margin: 1rem 0; }
code, pre { font: .9em/1.45 ui-monospace, monospace; background: var(--code); border-radius: 4px; }
code { padding: .1em .35em; }
pre { padding: .75rem 1rem; overflow-x: auto; }
pre code { padding: 0; }
.table { overflow-x: auto; }
table { border-collapse: collapse; width: 100%; }
th, td { text-align: left; vertical-align: top; padding: .4rem .75rem .4rem 0; border-bottom: 1px solid var(--line); }
.dim { color: var(--dim); }
ul { padding-left: 1.25rem; }
)css";

/// Filters the package list as one types; the list is complete without it.
constexpr std::string_view kSearch = R"js(<script>
const box = document.getElementById("search");
box.hidden = false;
box.addEventListener("input", () => {
  const words = box.value.toLowerCase().replaceAll("-", "_").split(/\s+/);
  for (const row of document.querySelectorAll("#packages tr")) {
    const text = row.textContent.toLowerCase().replaceAll("-", "_");
    row.hidden = !words.every(word => text.includes(word));
  }
});
</script>
)js";

std::string code(std::string_view text) { return std::format("<code>{}</code>", escape_html(text)); }

/// The version `cx add` would choose: search_entry()'s.
const IndexVersion& newest(const SitePackage& package) {
    if (const auto entry = search_entry(package.name, package.versions)) {
        for (const auto& v : package.versions) {
            if (v.version.to_string() == entry->version) {
                return v;
            }
        }
    }
    return package.versions.back();
}

std::string date(std::int64_t seconds) { return time::format_rfc3339(seconds).substr(0, 10); }

using ChecksOf = std::map<std::pair<std::string, std::string>, std::vector<const Check*>>;

std::string platforms_cell(const IndexVersion& v, const std::vector<const Check*>& checks) {
    std::string out;
    for (const auto* check : checks) {
        out += std::format("{}<span title=\"checked {}\">{} {}</span>", out.empty() ? "" : "<br>", date(check->checked),
                           check->ok ? "&#10003;" : "&#10007; failed:", escape_html(check->platform));
    }
    for (const auto& platform : v.platforms) {
        out += std::format("{}{}", out.empty() ? "" : "<br>", code(platform));
    }
    return out.empty() ? "<span class=\"dim\">not recorded</span>" : out;
}

std::string package_link(const std::set<std::string>& known, const std::string& name, const std::string& root) {
    return known.contains(name)
               ? std::format("<a href=\"{}packages/{}/index.html\">{}</a>", root, escape_html(name), escape_html(name))
               : escape_html(name);
}

std::string package_page(const SitePackage& package, const Site& site, const std::set<std::string>& known,
                         const std::set<std::string>& dependents, const ChecksOf& checks) {
    // "packages/fmt/" is two levels down, "packages/acme/zlib/" three.
    const std::string root = package.name.contains('/') ? "../../../" : "../../";
    const auto& shown = newest(package);
    const auto version = shown.version.to_string();
    std::string body =
        std::format("<p><a href=\"{}index.html\">{}</a></p>\n<h1>{} <span class=\"dim\">{}</span></h1>\n", root,
                    escape_html(site.title), escape_html(package.name), escape_html(version));
    if (shown.description) {
        body += std::format("<p>{}</p>\n", escape_html(*shown.description));
    }
    body += std::format("<pre><code>cx add {}</code></pre>\n", escape_html(package.name));
    std::string facts = shown.license ? "License: " + code(*shown.license) : "No license recorded";
    if (shown.language && shown.standard) {
        facts += std::format(" · {}{}", *shown.language == "c" ? "C" : "C++", shown.public_standard().value_or(0));
    }
    if (package.downloads) {
        facts += std::format(" · {} downloads", *package.downloads);
    }
    body += std::format("<p class=\"dim\">{}</p>\n", facts);

    std::string advisories;
    std::map<std::string, std::string> ids_of; // version -> its advisories
    for (const auto& a : site.advisories) {
        if (a.package != package.name) {
            continue;
        }
        const bool link = a.url && (a.url->starts_with("https://") || a.url->starts_with("http://"));
        std::string affected;
        for (const auto& v : a.versions) {
            affected += (affected.empty() ? "" : ", ") + v;
            ids_of[v] += "<br>" + escape_html(a.id);
        }
        advisories += std::format("<li>{}: {} <span class=\"dim\">({})</span></li>\n",
                                  link ? std::format("<a href=\"{}\">{}</a>", escape_html(*a.url), escape_html(a.id))
                                       : escape_html(a.id),
                                  escape_html(a.title),
                                  affected.empty() ? "no listed version" : "affects " + escape_html(affected));
    }

    body += "<h2>Versions</h2>\n<div class=\"table\"><table>\n<thead><tr><th>Version</th><th>Published</th>"
            "<th>Platforms</th></tr></thead>\n<tbody>\n";
    for (const auto& v : package.versions | std::views::reverse) {
        const auto text = v.version.to_string();
        const auto it = checks.find({package.name, text});
        const auto label = site.source_links
                               ? std::format("<a href=\"{}source/{}/{}/\">{}</a>", root, escape_html(package.name),
                                             escape_html(text), escape_html(text))
                               : escape_html(text);
        const auto ids = ids_of.find(text);
        body += std::format("<tr><td>{}{}{}</td><td>{}</td><td>{}</td></tr>\n", label, v.yanked ? " (yanked)" : "",
                            ids == ids_of.end() ? "" : ids->second,
                            v.published ? date(*v.published) : "<span class=\"dim\">unknown</span>",
                            platforms_cell(v, it == checks.end() ? std::vector<const Check*>{} : it->second));
    }
    body += "</tbody></table></div>\n";
    if (!advisories.empty()) {
        body += "<h2>Advisories</h2>\n<ul>\n" + advisories + "</ul>\n";
    }

    if (!shown.dependencies.empty()) {
        body += "<h2>Dependencies</h2>\n<ul>\n";
        for (const auto& dep : shown.dependencies) {
            body += std::format("<li>{} {}{}{}{}</li>\n", package_link(known, dep.name, root), code(dep.requirement),
                                dep.optional ? " (optional)" : "", dep.build ? " (to build it)" : "",
                                dep.platform ? " on " + code(*dep.platform) : "");
        }
        body += "</ul>\n";
    }
    if (!dependents.empty()) {
        body += "<h2>Used by</h2>\n<ul>\n";
        for (const auto& name : dependents) {
            body += std::format("<li>{}</li>\n", package_link(known, name, root));
        }
        body += "</ul>\n";
    }
    if (package.readme) {
        body += std::format("<h2>README</h2>\n<pre>{}</pre>\n", escape_html(*package.readme));
    }
    return site_page(std::format("{} - {}", package.name, site.title), root, body);
}

std::string index_page(const Site& site, const std::set<std::string>& known) {
    std::string body =
        std::format("<h1>{}</h1>\n<p class=\"dim\">{} packages · <a href=\"index.json\">index.json</a> · "
                    "<a href=\"feed.xml\">new versions</a>{}</p>\n"
                    "<input id=\"search\" type=\"search\" placeholder=\"Search\" aria-label=\"Search "
                    "packages\" hidden>\n<div class=\"table\"><table>\n<tbody id=\"packages\">\n",
                    escape_html(site.title), site.packages.size(),
                    site.account_link ? " · <a href=\"account\">Your account</a>" : "");
    for (const auto& package : site.packages) {
        const auto& shown = newest(package);
        body += std::format("<tr><td>{}</td><td>{}</td><td>{}</td></tr>\n", package_link(known, package.name, ""),
                            escape_html(shown.version.to_string()), escape_html(shown.description.value_or("")));
    }
    body += "</tbody></table></div>\n";
    body += kSearch;
    return site_page(site.title, "", body);
}

std::string index_json(const Site& site) {
    json::Array packages;
    for (const auto& package : site.packages) {
        const auto& shown = newest(package);
        json::Object item{{"name", package.name}, {"version", shown.version.to_string()}};
        if (shown.description) {
            item.emplace_back("description", *shown.description);
        }
        if (shown.license) {
            item.emplace_back("license", *shown.license);
        }
        if (package.downloads) {
            item.emplace_back("downloads", static_cast<std::int64_t>(*package.downloads));
        }
        packages.emplace_back(std::move(item));
    }
    return json::Value{json::Object{{"format_version", 1}, {"packages", std::move(packages)}}}.pretty() + "\n";
}

std::string feed(const Site& site) {
    struct Entry {
        std::int64_t published = 0;
        const SitePackage* package = nullptr;
        const IndexVersion* version = nullptr;
    };
    std::vector<Entry> entries;
    for (const auto& package : site.packages) {
        for (const auto& v : package.versions) {
            if (v.published && !v.yanked) { // an undated version isn't news
                entries.push_back({*v.published, &package, &v});
            }
        }
    }
    std::ranges::stable_sort(entries, std::ranges::greater{}, &Entry::published);
    entries.resize(std::min(entries.size(), kFeedEntries));
    const auto prefix = site.base_url.empty() ? std::string{} : site.base_url + "/";
    std::string out = std::format(
        "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
        "<feed xmlns=\"http://www.w3.org/2005/Atom\">\n  <title>{}</title>\n"
        "  <id>{}</id>\n  <author><name>{}</name></author>\n  <updated>{}</updated>\n"
        "  <link href=\"{}index.html\"/>\n",
        escape_html(site.title), escape_html(site.base_url.empty() ? "urn:cx:index" : site.base_url + "/feed.xml"),
        escape_html(site.title), time::format_rfc3339(entries.empty() ? 0 : entries.front().published),
        escape_html(prefix));
    for (const auto& e : entries) {
        const auto version = e.version->version.to_string();
        out += std::format(
            "  <entry>\n    <title>{0} {1}</title>\n    <id>urn:cx:{0}:{1}</id>\n    <updated>{2}</updated>\n"
            "    <link href=\"{3}packages/{0}/index.html\"/>\n    <summary>{4}</summary>\n  </entry>\n",
            escape_html(e.package->name), escape_html(version), time::format_rfc3339(e.published), escape_html(prefix),
            escape_html(e.version->description.value_or("")));
    }
    return out + "</feed>\n";
}

} // namespace

Result<std::vector<SitePackage>> collect_packages(const Storage& storage) {
    constexpr std::string_view kScopes = "scopes/";
    auto keys = storage.list();
    if (!keys) {
        return forward_error(keys);
    }
    std::vector<SitePackage> out;
    for (const auto& key : *keys) {
        // Package files are exactly where index_path() puts them ("fm/t/fmt"); that tells
        // them apart from config.toml, archives, overlays and signatures.
        const auto filename = key.substr(key.rfind('/') + 1);
        const auto name = key.starts_with(kScopes) ? key.substr(kScopes.size()) : filename; // "scopes/acme/zlib"
        if (!is_valid_name(filename) || !is_valid_package_name(name) || key != index_path(name)) {
            continue;
        }
        auto text = storage.read(key);
        if (!text) {
            return forward_error(text);
        }
        auto parsed = parse_index_file(text->value_or(""), name, key);
        if (!parsed) {
            return forward_error(parsed);
        }
        if (!parsed->empty()) {
            out.push_back({.name = name, .versions = std::move(*parsed)});
        }
    }
    std::ranges::sort(out, {}, &SitePackage::name);
    return out;
}

Result<std::vector<SitePackage>> collect_packages(const std::filesystem::path& root) {
    return collect_packages(LocalStorage{root});
}

std::optional<std::string> find_readme(const std::filesystem::path& dir) {
    constexpr std::size_t kMaxReadme = std::size_t{512} << 10U;
    const auto files = fs::list_files(dir, false);
    if (!files) {
        return std::nullopt;
    }
    for (const auto& file : *files) {
        auto name = file.filename().string();
        std::ranges::transform(name, name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (name == "readme" || name.starts_with("readme.")) {
            auto text = fs::read_file(file);
            return text && text->size() <= kMaxReadme ? std::optional{std::move(*text)} : std::nullopt;
        }
    }
    return std::nullopt;
}

std::string escape_html(std::string_view text) {
    // For attributes as well as text.
    std::string out;
    for (const char c : text) {
        switch (c) {
        case '&': out += "&amp;"; break;
        case '<': out += "&lt;"; break;
        case '>': out += "&gt;"; break;
        case '"': out += "&quot;"; break;
        case '\'': out += "&#39;"; break;
        default: out += static_cast<unsigned char>(c) < 0x20 && c != '\n' && c != '\t' ? ' ' : c;
        }
    }
    return out;
}

std::string site_page(const std::string& title, const std::string& root, const std::string& body) {
    return std::format("<!DOCTYPE html>\n<html lang=\"en\">\n<head>\n<meta charset=\"utf-8\">\n"
                       "<meta name=\"viewport\" content=\"width=device-width, initial-scale=1\">\n<title>{}</title>\n"
                       "<link rel=\"stylesheet\" href=\"{}style.css\">\n"
                       "<link rel=\"alternate\" type=\"application/atom+xml\" href=\"{}feed.xml\">\n</head>\n<body>\n"
                       "{}</body>\n</html>\n",
                       escape_html(title), root, root, body);
}

std::map<std::string, std::string> render_site(const Site& site) {
    std::set<std::string> known;
    std::map<std::string, std::set<std::string>> dependents;
    for (const auto& package : site.packages) {
        known.insert(package.name);
        for (const auto& dep : newest(package).dependencies) {
            dependents[dep.name].insert(package.name);
        }
    }
    ChecksOf checks;
    for (const auto& check : site.checks) {
        checks[{check.name, check.version}].push_back(&check);
    }
    std::map<std::string, std::string> out;
    out["index.html"] = index_page(site, known);
    out["style.css"] = std::string{kStyle};
    out["index.json"] = index_json(site);
    out["feed.xml"] = feed(site);
    for (const auto& package : site.packages) {
        out[std::format("packages/{}/index.html", package.name)] =
            package_page(package, site, known, dependents[package.name], checks);
    }
    return out;
}

} // namespace cx::registry

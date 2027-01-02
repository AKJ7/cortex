/**
 * @file index.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Registry indexes: reading, caching and signature checks of index files, and package archives.
 */
#include "cx/registry/index.hpp"

#include "cx/buildsys/cache.hpp"
#include "cx/commands/vendor.hpp"
#include "cx/config/config.hpp"
#include "cx/fetch/http.hpp"
#include "cx/formats/archive.hpp"
#include "cx/formats/sha256.hpp"
#include "cx/formats/toml.hpp"
#include "cx/formats/zip.hpp"
#include "cx/project/manifest.hpp"
#include "cx/support/fs.hpp"
#include "cx/support/lock.hpp"
#include "cx/support/term.hpp"
#include "cx/support/time.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <ranges>
#include <string_view>
#include <system_error>
#include <thread>

namespace cx::registry {
namespace {

std::string lower(std::string_view s) {
    std::string out{s};
    std::ranges::transform(out, out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

std::string replace_all(std::string text, std::string_view from, std::string_view to) {
    for (std::size_t pos = 0; (pos = text.find(from, pos)) != std::string::npos; pos += to.size()) {
        text.replace(pos, from.size(), to);
    }
    return text;
}


std::vector<std::string> string_list(const toml::Value* v) {
    std::vector<std::string> out;
    if (v != nullptr && v->is_array()) {
        for (const auto& item : v->as_array()) {
            if (item.is_string()) {
                out.push_back(item.as_string());
            }
        }
    }
    return out;
}

Result<IndexDependency> parse_dependency(const std::string& dep, const toml::Value& value, const std::string& where) {
    if (value.is_string()) {
        return IndexDependency{.name = dep, .requirement = value.as_string()};
    }
    if (!value.is_table()) {
        return fail("{}: dependency `{}` must be a requirement string or a table", where, dep);
    }
    const auto* req = value.find("version");
    if (req == nullptr || !req->is_string()) {
        return fail("{}: dependency `{}` needs a `version`", where, dep);
    }
    IndexDependency out{.name = dep, .requirement = req->as_string()};
    if (const auto* opt = value.find("optional"); opt != nullptr && opt->is_bool()) {
        out.optional = opt->as_bool();
    }
    if (const auto* defaults = value.find("default-features"); defaults != nullptr && defaults->is_bool()) {
        out.default_features = defaults->as_bool();
    }
    out.features = string_list(value.find("features"));
    if (const auto* target = value.find("target"); target != nullptr && target->is_string()) {
        out.platform = target->as_string();
    }
    if (const auto* build = value.find("build"); build != nullptr && build->is_bool()) {
        out.build = build->as_bool();
    }
    return out;
}

/// A path inside a package, as `strip-prefix` and overlay files give it: relative,
/// `/`-separated, never leaving the package.
bool safe_relative(std::string_view p, bool allow_empty) {
    if (p.empty()) {
        return allow_empty;
    }
    if (p.starts_with('/') || p.find('\\') != std::string_view::npos || p.find(':') != std::string_view::npos) {
        return false;
    }
    std::size_t start = 0;
    while (start <= p.size()) {
        const auto end = std::min(p.find('/', start), p.size());
        const auto part = p.substr(start, end - start);
        if (part.empty() || part == "." || part == "..") {
            return false;
        }
        start = end + 1;
    }
    return true;
}

Result<void> parse_seed_fields(const toml::Value& entry, const std::string& where, IndexVersion& out) {
    if (const auto* url = entry.find("url"); url != nullptr) {
        if (!url->is_string() || url->as_string().empty()) {
            return fail("{}: `url` must be the archive's URL", where);
        }
        out.url = url->as_string();
    }
    if (const auto* prefix = entry.find("strip-prefix"); prefix != nullptr) {
        if (!prefix->is_string() || !safe_relative(prefix->as_string(), true)) {
            return fail("{}: `strip-prefix` must be a relative directory inside the archive", where);
        }
        out.strip_prefix = prefix->as_string();
    }
    if (const auto* options = entry.find("options"); options != nullptr) {
        if (!options->is_table()) {
            return fail("{}: `options` must be a table of CMake options, e.g. `{{ FMT_TEST = \"OFF\" }}`", where);
        }
        for (const auto& [key, value] : options->as_table()) {
            if (value.is_string()) {
                out.options[key] = value.as_string();
            } else if (value.is_bool()) {
                out.options[key] = value.as_bool() ? "ON" : "OFF";
            } else if (value.is_integer()) {
                out.options[key] = std::to_string(value.as_integer());
            } else {
                return fail("{}: option `{}` must be a string, boolean or integer", where, key);
            }
        }
    }
    if (const auto* overlay = entry.find("overlay"); overlay != nullptr) {
        if (!overlay->is_table()) {
            return fail("{}: `overlay` must be a table of files and their `sha256:` checksums", where);
        }
        for (const auto& [file, checksum] : overlay->as_table()) {
            if (!safe_relative(file, false) || file == ".cx-ok") {
                return fail("{}: overlay file `{}` must be a relative path inside the package", where, file);
            }
            if (!checksum.is_string() || !checksum.as_string().starts_with("sha256:")) {
                return fail("{}: overlay file `{}` needs a `sha256:<hex>` checksum", where, file);
            }
            out.overlay[file] = checksum.as_string();
        }
        if (out.overlay.contains("cx.toml") && !out.cx_package) {
            return fail("{}: its overlay has a `cx.toml`, which makes it a cx package; set `build = \"cx\"`", where);
        }
    }
    return {};
}

Result<IndexVersion> parse_version(const toml::Value& entry, const std::string& name) {
    const auto text = [&](std::string_view key) -> std::optional<std::string> {
        const auto* v = entry.find(key);
        return v != nullptr && v->is_string() ? std::optional{v->as_string()} : std::nullopt;
    };
    const auto version_text = text("version");
    if (!version_text) {
        return fail("an entry for `{}` has no `version`", name);
    }
    auto version = Version::parse(*version_text);
    if (!version) {
        return forward_error(version);
    }
    IndexVersion out;
    out.version = std::move(*version);
    if (const auto* revision = entry.find("revision"); revision != nullptr) {
        constexpr std::int64_t kMost = 1'000'000;
        if (!revision->is_integer() || revision->as_integer() < 1 || revision->as_integer() > kMost) {
            return fail("`{}` {}: `revision` must be a whole number from 1", name, out.version);
        }
        out.revision = static_cast<int>(revision->as_integer());
    }
    out.upstream_version = text("upstream-version").value_or(*version_text);
    out.checksum = text("checksum").value_or("");
    if (const auto* yanked = entry.find("yanked"); yanked != nullptr && yanked->is_bool()) {
        out.yanked = yanked->as_bool();
    }
    const auto build = text("build").value_or("cx");
    if (build != "cx" && build != "cmake") {
        return fail("`{}` {} has unknown build kind `{}`", name, out.version, build);
    }
    out.cx_package = build == "cx";
    if (const auto* script = entry.find("build-script"); script != nullptr && script->is_bool()) {
        out.build_script = script->as_bool();
    }
    if (const auto* freestanding = entry.find("freestanding"); freestanding != nullptr && freestanding->is_bool()) {
        out.freestanding = freestanding->as_bool();
    }
    out.language = text("language");
    out.description = text("description");
    out.license = text("license");
    out.homepage = text("homepage");
    out.links = text("links");
    out.header = text("header");
    if (const auto* link_all = entry.find("link-all"); link_all != nullptr && link_all->is_bool()) {
        out.link_all = link_all->as_bool();
    }
    out.cx_version = text("cx-version");
    if (const auto published = text("published")) {
        auto seconds = time::parse_rfc3339(*published);
        if (!seconds) {
            return fail("`{}` {}: `published`: {}", name, out.version, seconds.error().message());
        }
        out.published = *seconds;
    }
    if (const auto* standard = entry.find("standard"); standard != nullptr && standard->is_integer()) {
        out.standard = static_cast<int>(standard->as_integer());
    }
    if (const auto* standard = entry.find("interface-standard"); standard != nullptr && standard->is_integer()) {
        out.interface_standard = static_cast<int>(standard->as_integer());
    }
    out.targets = string_list(entry.find("targets"));
    out.languages = string_list(entry.find("languages"));
    out.platforms = string_list(entry.find("platforms"));
    const auto where = std::format("`{}` {}", name, out.version);
    for (const auto& key : out.platforms) {
        if (auto checked = cfg::check_key(key); !checked) {
            return fail("{}: `platforms`: {}", where, checked.error().message());
        }
    }
    if (auto seed = parse_seed_fields(entry, where, out); !seed) {
        return forward_error(seed);
    }
    if (const auto* binaries = entry.find("binary"); binaries != nullptr) {
        if (!binaries->is_array()) {
            return fail("{}: `binary` must be an array of tables (`[[version.binary]]`)", where);
        }
        for (const auto& item : binaries->as_array()) {
            const auto field = [&](std::string_view key) -> std::string {
                const auto* v = item.is_table() ? item.find(key) : nullptr;
                return v != nullptr && v->is_string() ? v->as_string() : std::string{};
            };
            IndexBinary binary{.platform = field("platform"),
                               .url = field("url"),
                               .checksum = field("checksum"),
                               .bins = item.is_table() ? string_list(item.find("bins")) : std::vector<std::string>{}};
            if (binary.platform.empty() || binary.url.empty() || !binary.checksum.starts_with("sha256:") ||
                binary.bins.empty()) {
                return fail("{}: a `[[version.binary]]` needs `platform`, `url`, `checksum = \"sha256:<hex>\"` and "
                            "`bins`",
                            where);
            }
            if (std::ranges::contains(out.binaries, binary.platform, &IndexBinary::platform)) {
                return fail("{}: two `[[version.binary]]` entries for `{}`", where, binary.platform);
            }
            out.binaries.push_back(std::move(binary));
        }
    }
    if (const auto* deps = entry.find("dependencies"); deps != nullptr && deps->is_table()) {
        for (const auto& [dep, value] : deps->as_table()) {
            auto parsed = parse_dependency(dep, value, where);
            if (!parsed) {
                return forward_error(parsed);
            }
            out.dependencies.push_back(std::move(*parsed));
        }
    }
    if (const auto* features = entry.find("features"); features != nullptr && features->is_table()) {
        for (const auto& [feature, enables] : features->as_table()) {
            out.features[feature] = string_list(&enables);
        }
    }
    return out;
}

/// Validators stored next to a cached index file.
struct CacheMeta {
    std::optional<std::string> etag;
    std::optional<std::string> last_modified;
};

CacheMeta read_meta(const std::filesystem::path& file) {
    CacheMeta meta;
    auto doc = toml::parse_file(file.string() + ".meta");
    if (!doc) {
        return meta;
    }
    if (const auto* v = toml::find(*doc, "etag"); v != nullptr && v->is_string()) {
        meta.etag = v->as_string();
    }
    if (const auto* v = toml::find(*doc, "last-modified"); v != nullptr && v->is_string()) {
        meta.last_modified = v->as_string();
    }
    return meta;
}

Result<void> write_cache(const std::filesystem::path& file, const http::Response& response) {
    std::string meta;
    if (response.etag) {
        meta += "etag = " + toml::quote(*response.etag) + "\n";
    }
    if (response.last_modified) {
        meta += "last-modified = " + toml::quote(*response.last_modified) + "\n";
    }
    return fs::write_file(file, response.body).and_then([&] { return fs::write_file(file.string() + ".meta", meta); });
}

Result<void> verify_checksum(const std::string& name, const IndexVersion& version, std::string_view bytes) {
    const auto actual = "sha256:" + sha256_hex(bytes);
    if (actual != version.checksum) {
        return fail("checksum mismatch for `{}` {}: the index says {}, the archive is {}", name, version.version,
                    version.checksum.empty() ? "<none>" : version.checksum, actual);
    }
    return {};
}

/// The single directory in `dir`, which an archive without `strip-prefix` must have.
Result<std::filesystem::path> only_directory(const std::filesystem::path& dir) {
    std::error_code ec;
    std::vector<std::filesystem::path> entries;
    for (std::filesystem::directory_iterator it{dir, ec}, end; !ec && it != end; it.increment(ec)) {
        entries.push_back(it->path());
    }
    if (ec) {
        return fail("could not list `{}`: {}", dir.string(), ec.message());
    }
    if (entries.size() != 1 || !fs::is_directory(entries.front())) {
        return fail("the archive has no single top directory; the index entry needs `strip-prefix` (\"\" for none)");
    }
    return entries.front();
}

Result<void> verify_overlay(const std::string& name, const IndexVersion& version, const std::string& file,
                            const std::string& expected, std::string_view bytes) {
    const auto actual = "sha256:" + sha256_hex(bytes);
    if (actual != expected) {
        return fail("checksum mismatch for the overlay file `{}` of `{}` {}: the index says {}, the file is {}", file,
                    name, version.version, expected, actual);
    }
    return {};
}

} // namespace

Result<void> unpack_archive(std::string_view bytes, const std::filesystem::path& dir, const IndexVersion& version) {
    const auto limits = config::current().archive_limits();
    const bool zip_archive = bytes.starts_with(std::string_view{"PK\x03\x04", 4});
    if (!zip_archive && !version.strip_prefix) {
        // cx's own archives: a single top-level directory (<name>-<version>/).
        return fs::create_directories(dir).and_then(
            [&] { return archive::extract_tar_gz(bytes, dir, {.strip_components = 1, .limits = limits}); });
    }
    auto tmp = dir;
    tmp += ".cx-unpack";
    auto done =
        fs::remove_all(tmp)
            .and_then([&](std::uintmax_t) { return fs::create_directories(tmp); })
            .and_then([&] {
                return zip_archive ? zip::extract(bytes, tmp, limits)
                                   : archive::extract_tar_gz(bytes, tmp, {.limits = limits});
            })
            .and_then([&]() -> Result<std::filesystem::path> {
                if (!version.strip_prefix) {
                    return only_directory(tmp);
                }
                const auto top = (tmp / *version.strip_prefix).lexically_normal();
                if (!fs::is_directory(top)) {
                    return fail("`strip-prefix = {}` names no directory in the archive",
                                toml::quote(*version.strip_prefix));
                }
                return top;
            })
            .and_then([&](const std::filesystem::path& top) {
                if (top == tmp.lexically_normal()) {
                    return fs::rename(tmp, dir); // strip-prefix = "": the archive is the package
                }
                return fs::rename(top, dir);
            });
    (void)fs::remove_all(tmp);
    return done;
}

Result<std::vector<IndexVersion>> parse_index_file(std::string_view text, const std::string& name,
                                                   std::string_view source) {
    return toml::parse(text, source).and_then([&](const toml::Table& doc) -> Result<std::vector<IndexVersion>> {
        std::vector<IndexVersion> list;
        if (const auto* entries = toml::find(doc, "version"); entries != nullptr && entries->is_array()) {
            for (const auto& entry : entries->as_array()) {
                auto version = parse_version(entry, name);
                if (!version) {
                    return forward_error(version);
                }
                list.push_back(std::move(*version));
            }
        }
        std::ranges::stable_sort(list, [](const IndexVersion& a, const IndexVersion& b) {
            return a.version == b.version ? a.revision < b.revision : a.version < b.version;
        });
        return list;
    });
}

namespace {

/// Calls `visit` with the entries of each version, which are next to each other.
template <typename Visit>
void each_version(const std::vector<IndexVersion>& all, const Visit& visit) {
    for (auto first = all.begin(); first != all.end();) {
        const auto last =
            std::ranges::find_if(first, all.end(), [&](const IndexVersion& v) { return v.version != first->version; });
        visit(std::span<const IndexVersion>{first, last});
        first = last;
    }
}

} // namespace

const IndexVersion& current_revision(std::span<const IndexVersion> revisions) {
    for (const auto& v : revisions | std::views::reverse) {
        if (!v.yanked) {
            return v;
        }
    }
    return revisions.back();
}

std::vector<IndexVersion> current_revisions(const std::vector<IndexVersion>& all) {
    std::vector<IndexVersion> out;
    each_version(all, [&](std::span<const IndexVersion> revisions) { out.push_back(current_revision(revisions)); });
    return out;
}

std::string revision_label(const IndexVersion& version) {
    return version.revision == 1 ? version.version.to_string()
                                 : std::format("{}~{}", version.version, version.revision);
}

std::string serialize_index_version(const IndexVersion& v) {
    const auto list = [](const std::vector<std::string>& items) {
        std::string out = "[";
        for (std::size_t i = 0; i < items.size(); ++i) {
            out += (i == 0 ? "" : ", ") + toml::quote(items[i]);
        }
        return out + "]";
    };
    std::string out = "[[version]]\n";
    out += std::format("version = {}\n", toml::quote(v.version.to_string()));
    if (v.revision != 1) {
        out += std::format("revision = {}\n", v.revision);
    }
    if (!v.upstream_version.empty() && v.upstream_version != v.version.to_string()) {
        out += std::format("upstream-version = {}\n", toml::quote(v.upstream_version));
    }
    if (v.description) {
        out += std::format("description = {}\n", toml::quote(*v.description));
    }
    if (v.license) {
        out += std::format("license = {}\n", toml::quote(*v.license));
    }
    if (v.homepage) {
        out += std::format("homepage = {}\n", toml::quote(*v.homepage));
    }
    if (v.links) {
        out += std::format("links = {}\n", toml::quote(*v.links));
    }
    out += std::format("build = \"{}\"\n", v.cx_package ? "cx" : "cmake");
    out += std::format("checksum = {}\n", toml::quote(v.checksum));
    if (v.build_script) {
        out += "build-script = true\n";
    }
    if (v.language && v.standard) {
        out += std::format("language = {}\nstandard = {}\n", toml::quote(*v.language), *v.standard);
        if (v.interface_standard) {
            out += std::format("interface-standard = {}\n", *v.interface_standard);
        }
    }
    if (v.freestanding) {
        out += std::format("freestanding = {}\n", *v.freestanding);
    }
    if (!v.languages.empty()) {
        out += std::format("languages = {}\n", list(v.languages));
    }
    if (!v.platforms.empty()) {
        out += std::format("platforms = {}\n", list(v.platforms));
    }
    if (v.cx_version) {
        out += std::format("cx-version = {}\n", toml::quote(*v.cx_version));
    }
    if (v.published) {
        out += std::format("published = {}\n", toml::quote(time::format_rfc3339(*v.published)));
    }
    if (v.yanked) {
        out += "yanked = true\n";
    }
    if (!v.targets.empty()) {
        out += std::format("targets = {}\n", list(v.targets));
    }
    if (v.url) {
        out += std::format("url = {}\n", toml::quote(*v.url));
    }
    if (v.header) {
        out += std::format("header = {}\n", toml::quote(*v.header));
    }
    if (v.link_all) {
        out += std::format("link-all = {}\n", *v.link_all);
    }
    if (v.strip_prefix) {
        out += std::format("strip-prefix = {}\n", toml::quote(*v.strip_prefix));
    }
    if (!v.options.empty()) {
        std::string table;
        for (const auto& [key, value] : v.options) {
            table += std::format("{}{} = {}", table.empty() ? "" : ", ", toml::format_key(key), toml::quote(value));
        }
        out += std::format("options = {{ {} }}\n", table);
    }
    if (!v.dependencies.empty()) {
        out += "\n[version.dependencies]\n";
        auto deps = v.dependencies;
        std::ranges::sort(deps, {}, &IndexDependency::name);
        for (const auto& d : deps) {
            if (!d.optional && d.features.empty() && d.default_features && !d.platform && !d.build) {
                out += std::format("{} = {}\n", toml::format_key(d.name), toml::quote(d.requirement));
                continue;
            }
            std::string table = "{ version = " + toml::quote(d.requirement);
            if (d.optional) {
                table += ", optional = true";
            }
            if (!d.features.empty()) {
                table += ", features = " + list(d.features);
            }
            if (!d.default_features) {
                table += ", default-features = false";
            }
            if (d.platform) {
                table += ", target = " + toml::quote(*d.platform);
            }
            if (d.build) {
                table += ", build = true";
            }
            out += std::format("{} = {} }}\n", toml::format_key(d.name), table);
        }
    }
    if (!v.features.empty()) {
        out += "\n[version.features]\n";
        for (const auto& [feature, enables] : v.features) {
            out += std::format("{} = {}\n", toml::format_key(feature), list(enables));
        }
    }
    if (!v.overlay.empty()) {
        out += "\n[version.overlay]\n";
        for (const auto& [file, checksum] : v.overlay) {
            out += std::format("{} = {}\n", toml::format_key(file), toml::quote(checksum));
        }
    }
    for (const auto& b : v.binaries) {
        out += std::format("\n[[version.binary]]\nplatform = {}\nurl = {}\nchecksum = {}\nbins = {}\n",
                           toml::quote(b.platform), toml::quote(b.url), toml::quote(b.checksum), list(b.bins));
    }
    return out;
}

bool builds_on(const IndexVersion& version, const cfg::Platform& platform) {
    return version.platforms.empty() ||
           std::ranges::any_of(version.platforms, [&](const std::string& key) { return cfg::applies(key, platform); });
}

std::optional<std::filesystem::path> file_url_path(std::string_view url) {
    if (!url.starts_with("file://")) {
        return std::nullopt;
    }
    auto rest = url.substr(7);
#ifdef _WIN32
    // file:///C:/index -> C:/index
    if (rest.size() >= 3 && rest[0] == '/' && rest[2] == ':') {
        rest.remove_prefix(1);
    }
#endif
    return std::filesystem::path{std::string{rest}};
}

std::string index_path(std::string_view name) {
    const auto n = lower(name);
    if (!package_scope(n).empty()) {
        return "scopes/" + n; // never below a plain package's file, such as `ac/me/acme`
    }
    switch (n.size()) {
    case 1: return "1/" + n;
    case 2: return "2/" + n;
    case 3: return std::format("3/{}/{}", n[0], n);
    default: return std::format("{}/{}/{}", n.substr(0, 2), n.substr(2, 2), n);
    }
}

Result<std::string> registry_url(const std::optional<std::string>& name) {
    return config::current().registry_url(name);
}

Result<std::filesystem::path> registry_caches() {
    if (const char* moved = std::getenv("CX_REGISTRY_CACHE"); moved != nullptr && *moved != '\0') {
        return std::filesystem::path{moved};
    }
    return fs::cache_dir().transform([](const std::filesystem::path& cache) { return cache / "registry"; });
}

Result<Index> Index::open(const std::string& url, std::optional<std::string> name, TokenSource token,
                          std::vector<signing::PublicKey> keys, std::optional<IndexMirror> mirror,
                          const std::optional<std::filesystem::path>& caches) {
    Index index;
    index.url_ = url;
    index.name_ = std::move(name);
    index.token_source_ = std::move(token);
    index.keys_ = std::move(keys);
    // Where a URL points: an HTTP base, or a local directory.
    const auto locate = [](const std::string& where, std::string& base, std::filesystem::path& root) -> Result<void> {
        if (http::is_http_url(where)) {
            base = where;
            while (base.ends_with('/')) {
                base.pop_back();
            }
        } else if (auto path = file_url_path(where)) {
            root = *path;
        } else if (where.find("://") != std::string::npos) {
            return fail("unsupported registry URL `{}`: use https://, http:// or file://", where);
        } else {
            auto absolute = fs::absolute(where);
            if (!absolute) {
                return forward_error(absolute);
            }
            root = *absolute;
        }
        return {};
    };
    if (auto located = locate(url, index.upstream_base_, index.upstream_root_); !located) {
        return forward_error(located);
    }
    // These belong to a configured registry: only that registry's index URL uses them.
    const auto& config = config::current();
    const auto configured = config.registry_url(index.name_);
    index.list_required_ = configured && *configured == url && config.requires_signed_list(index.name_);
    if (!mirror) {
        if (configured && *configured == url) {
            if (const auto found = config.mirror(index.name_)) {
                mirror = IndexMirror{
                    .url = found->url, .archives = found->archives, .token = config::mirror_token_source(index.name_)};
            }
        }
    }
    if (mirror) {
        if (auto located = locate(mirror->url, index.base_, index.root_); !located) {
            return std::unexpected(std::move(located).error().with_context(
                std::format("the mirror of registry `{}`", config::registry_name(index.name_))));
        }
        index.mirror_ = mirror->url;
        index.mirror_archives_ = mirror->archives;
        index.mirror_token_source_ = std::move(mirror->token);
    } else {
        index.base_ = index.upstream_base_;
        index.root_ = index.upstream_root_;
    }
    auto cache = caches ? Result<std::filesystem::path>{*caches} : registry_caches();
    if (!cache) {
        return forward_error(cache);
    }
    // Keyed by the index URL, not the mirror: switching a mirror on or off keeps the cache.
    index.cache_ = *cache / fs::hex(fs::fnv1a(url)).substr(0, 12);

    // From the disk cache if possible: a locked build should not need the network.
    return index.load_config(true).transform([&] { return std::move(index); });
}

Result<Index> Index::open_vendored(const std::string& url, const std::filesystem::path& vendor_dir) {
    Index index;
    index.url_ = url;
    index.vendor_ = vendor_dir;
    index.root_ = vendor_dir / "index";
    index.upstream_root_ = index.root_;
    return index;
}

std::filesystem::path Index::cached_index_file(const std::string& relative) const {
    return cache_ / "index" / relative;
}

std::filesystem::path Index::extracted_dir(const std::string& name, const IndexVersion& version) const {
    return cache_ / "src" / std::format("{}-{}", package_file_name(name), revision_label(version));
}

std::filesystem::path Index::cached_archive(const std::string& name, const IndexVersion& version) const {
    return cache_ / "archives" / std::format("{}-{}.tar.gz", package_file_name(name), revision_label(version));
}

Result<std::optional<std::string>> Index::token() const {
    if (!token_) {
        if (!token_source_) {
            token_.emplace();
        } else {
            auto found = token_source_();
            if (!found) {
                return forward_error(found);
            }
            token_ = std::move(*found);
        }
    }
    return *token_;
}

Result<http::Request> Index::request(std::string url) const {
    http::Request out{.url = std::move(url)};
    // A mirror gets only its own token, and the registry's token only goes to the registry.
    if (mirror_ && is_http() && http::same_origin(out.url, base_)) {
        if (!mirror_token_) {
            if (!mirror_token_source_) {
                mirror_token_.emplace();
            } else {
                auto found = mirror_token_source_();
                if (!found) {
                    return forward_error(found);
                }
                mirror_token_ = std::move(*found);
            }
        }
        out.token = *mirror_token_;
        return out;
    }
    if (upstream_base_.empty() || !http::same_origin(out.url, upstream_base_)) {
        return out;
    }
    return token().transform([&](std::optional<std::string> t) {
        out.token = std::move(t);
        return std::move(out);
    });
}

Result<http::Request> Index::api_request(std::string url) const {
    http::Request out{.url = std::move(url)};
    if (!api_ || !http::same_origin(out.url, *api_)) {
        return out;
    }
    return token().transform([&](std::optional<std::string> t) {
        out.token = std::move(t);
        return std::move(out);
    });
}

Error Index::status_error(long status, const std::string& url) const {
    if (status == 401 || status == 403) {
        const auto login = name_ ? std::format("cx login --registry {}", *name_) : std::string{"cx login"};
        if (mirror_ && is_http() && http::same_origin(url, base_)) {
            return Error{
                std::format("the mirror `{}` of registry `{}` refused `{}` (HTTP {}): {}; set "
                            "`mirror-credential-provider` in the registry's `[registries.{}]` table",
                            *mirror_, url_, url, status,
                            mirror_token_ && *mirror_token_ ? "the token was not accepted" : "it needs a token",
                            config::registry_name(name_)),
                ErrorKind::Network};
        }
        return Error{std::format("registry `{}` refused `{}` (HTTP {}): {}; run `{}` to store a token", url_, url,
                                 status, token_ && *token_ ? "the token was not accepted" : "it needs a token", login),
                     ErrorKind::Network};
    }
    if (mirror_) {
        return Error{
            std::format("the mirror `{}` of registry `{}` answered HTTP {} for `{}`", *mirror_, url_, status, url),
            ErrorKind::Network};
    }
    return Error{std::format("registry `{}` answered HTTP {} for `{}`", url_, status, url), ErrorKind::Network};
}

std::string Index::archive_url(const std::string& name, const Version& version) const {
    return replace_all(replace_all(download_, "{name}", package_file_name(name)), "{version}", version.to_string());
}

std::string Index::archive_url(const std::string& name, const IndexVersion& version) const {
    return version.url ? *version.url : archive_url(name, version.version);
}

std::string Index::archive_location(const std::string& name, const IndexVersion& version) const {
    const auto url = archive_url(name, version);
    const bool absolute = url.find("://") != std::string::npos;
    const auto join = [](const std::string& base, const std::filesystem::path& root, std::string_view relative) {
        return base.empty() ? (root / relative).string() : std::format("{}/{}", base, relative);
    };
    if (mirror_ && mirror_archives_) {
        if (!absolute) {
            return join(base_, root_, url);
        }
        // The registry's own archives keep their place under the mirror; anything else is
        // found by its checksum, so the mirror needs no copy of other hosts' layouts.
        if (!upstream_base_.empty() && url.starts_with(upstream_base_ + "/")) {
            return join(base_, root_, std::string_view{url}.substr(upstream_base_.size() + 1));
        }
        auto digest = std::string_view{version.checksum};
        if (digest.starts_with("sha256:")) {
            digest.remove_prefix(7);
        }
        return join(base_, root_, std::format("archives/{}", digest));
    }
    return absolute ? url : join(upstream_base_, upstream_root_, url);
}

std::optional<std::string> Index::archive_copy(const IndexVersion& version) const {
    constexpr std::string_view kSha256 = "sha256:";
    const bool upstream = version.url && version.url->contains("://");
    if (!archive_mirror_ || !upstream || (mirror_ && mirror_archives_) || !version.checksum.starts_with(kSha256)) {
        return std::nullopt;
    }
    return std::format("{}/archives/{}", *archive_mirror_, std::string_view{version.checksum}.substr(kSha256.size()));
}

Result<std::string> Index::read_copy(const std::string& name, const IndexVersion& version, Error problem) {
    const auto copy = archive_copy(version);
    if (!copy) {
        return std::unexpected(std::move(problem));
    }
    auto bytes = http::is_http_url(*copy)
                     ? request(*copy).and_then([](const http::Request& r) { return http::get(r); })
                           .and_then([&](http::Response response) -> Result<std::string> {
                               if (!response.ok()) {
                                   return std::unexpected(status_error(response.status, *copy));
                               }
                               return std::move(response.body);
                           })
                     : fs::read_file(file_url_path(*copy).value_or(std::filesystem::path{*copy}));
    if (!bytes || !verify_checksum(name, version, *bytes)) {
        return std::unexpected(std::move(problem)); // what is wrong upstream is what matters
    }
    term::warn(std::format("the archive of `{}` {} came from the index's mirror: {}", name, version.version,
                           problem.message()));
    return bytes;
}

std::string Index::binary_location(const IndexBinary& binary) const {
    if (binary.url.find("://") != std::string::npos) {
        return binary.url;
    }
    // Relative: a file of the registry, which a mirror serves too.
    const bool mirrored = mirror_ && mirror_archives_;
    const auto& base = mirrored ? base_ : upstream_base_;
    const auto& root = mirrored ? root_ : upstream_root_;
    return base.empty() ? (root / std::filesystem::path{binary.url}.make_preferred()).string()
                        : std::format("{}/{}", base, binary.url);
}

std::filesystem::path Index::cached_overlay(const std::string& name, const IndexVersion& version) const {
    return cache_ / "archives" / std::format("{}-{}.overlay", package_file_name(name), revision_label(version));
}

Result<std::optional<std::string>> Index::load_signed(const std::string& relative, bool allow_cached,
                                                      bool past_caches) {
    auto text = load_unverified(relative, allow_cached, past_caches);
    if (!text || !*text || keys_.empty()) {
        return text;
    }
    // Checked before anything is parsed, cached copies included.
    return load_unverified(relative + ".sig", allow_cached, past_caches)
        .and_then([&](const std::optional<std::string>& signature) -> Result<void> {
            if (!signature) {
                return fail("`{}` in the registry at `{}` has no signature (`{}.sig`), but cx is configured to "
                            "trust only signed index files from it",
                            relative, url_, relative);
            }
            return signing::verify(**text, *signature, keys_, std::format("{}/{}", url_, relative));
        })
        .transform([&] { return std::move(*text); });
}

Result<std::optional<std::string>> Index::load_text(const std::string& relative, bool allow_cached) {
    const auto cached = cached_index_file(relative);
    // What the cache has was checked when it was downloaded, and that will do for a locked package.
    const bool from_cache = is_http() && (allow_cached || http::offline()) && fs::exists(cached);
    if (keys_.empty() || from_cache || (is_http() && http::offline())) {
        return load_signed(relative, allow_cached);
    }
    // Once with what the caches have. If that doesn't fit together, the index may have been published between
    // two of the requests: once more, past the caches between here and the server.
    std::optional<Error> problem;
    for (const bool again : {false, true}) {
        auto list = file_list(allow_cached && !again, again);
        if (!list) {
            return forward_error(list);
        }
        if (*list == nullptr) {
            return load_signed(relative, allow_cached);
        }
        const auto listed = (*list)->files.find(relative);
        if (listed == (*list)->files.end()) {
            if (!again && (!list_current_ || !is_http())) {
                continue; // it may have been added since cx read the list
            }
            if (is_http()) {
                (void)fs::remove_file(cached);
            }
            return std::optional<std::string>{};
        }
        const auto is_listed = [&](std::string_view text) { return "sha256:" + sha256_hex(text) == listed->second; };
        if (is_http() && fs::exists(cached) && fs::exists(cached.string() + ".sig")) {
            if (const auto text = fs::read_file(cached); text && is_listed(*text)) {
                if (auto known = load_signed(relative, true)) {
                    if (list_current_) {
                        fresh_.insert(relative);
                    }
                    return known; // unchanged, so there is nothing to ask the server
                }
            }
        }
        auto text = load_signed(relative, false, again);
        if (text && *text && is_listed(**text)) {
            return text;
        }
        problem =
            !text
                ? std::move(text).error()
                : Error{std::format("`{}` in the registry at `{}` {}, so it is not what the registry "
                                    "published last: it may be an old copy, or the registry is being updated; "
                                    "try again in a few minutes",
                                    relative, url_,
                                    *text ? std::format("isn't the one its signed list (`{}`) names", kFileList)
                                          : std::format("is missing, but its signed list (`{}`) names it", kFileList))};
    }
    return std::unexpected(std::move(*problem));
}

Result<const FileList*> Index::file_list(bool allow_cached, bool past_caches) {
    const std::string file{kFileList};
    const auto expired = [&](const FileList& list) { return list.expires && time::system_now() > *list.expires; };
    if (list_ && !past_caches && (list_current_ || allow_cached) && (allow_cached || !expired(*list_))) {
        return &*list_;
    }
    if (no_list_ && !past_caches) {
        return nullptr;
    }
    // Whoever got hold of a key could date a list so late that every real one looks old, for good.
    constexpr std::int64_t kClockSkew = 24 * 60 * 60;
    const auto from_future = [](const FileList& list) { return list.created > time::system_now() + kClockSkew; };
    const auto what = std::format("{}/{}", url_, kFileList);
    // The newest list cx has accepted from this registry. Kept apart from the cached download, so that a server
    // can't replace it with an older one.
    const auto accepted = cache_ / "accepted-files.toml";
    std::optional<FileList> seen;
    if (const auto text = fs::read_file(accepted)) {
        if (auto parsed = parse_file_list(*text, accepted.string()); parsed && !from_future(*parsed)) {
            seen = std::move(*parsed);
        }
    }

    auto text = load_signed(file, allow_cached, past_caches);
    if (!text) {
        // A new key may be named in config.toml only, which a trusted one has signed.
        auto adopted = load_signed("config.toml", allow_cached, past_caches)
                           .and_then([&](const std::optional<std::string>& config) {
                               return toml::parse(config.value_or(""), url_ + "/config.toml");
                           })
                           .and_then([&](const toml::Table& config) { return adopt_keys(config); });
        auto retried = adopted ? load_signed(file, allow_cached, true) : text;
        // The list and its signature are two files, and every publish replaces both: while others publish, cx can
        // get one of each more than once. A registry whose config.toml a trusted key signed gets a few more tries.
        constexpr int kTries = 4;
        for (int i = 0; adopted && !retried && retried.error().kind() != ErrorKind::Network && is_http() &&
                        !http::offline() && i < kTries;
             ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds{100} * (1 << i));
            retried = load_signed(file, allow_cached, true);
        }
        if (retried) {
            text = std::move(retried);
        } else {
            return forward_error(text);
        }
    }
    if (!*text) {
        if (seen || list_required_) {
            return fail("the registry at `{}` has no signed list of its files (`{}`){}, so cx can't tell its current "
                        "files from old copies{}",
                        url_, kFileList, seen ? " any more" : "",
                        seen ? std::string{"; its maintainers can write it with `cx index sign`"}
                             : std::string{"; `cx index sign` writes it"});
        }
        no_list_ = true;
        return nullptr;
    }
    auto parsed = parse_file_list(**text, what);
    if (!parsed) {
        return forward_error(parsed);
    }
    if (from_future(*parsed)) {
        return fail("the signed list of the files of the registry at `{}` was made on {}, which is in the future; this "
                    "computer's clock says {}",
                    url_, time::format_rfc3339(parsed->created), time::format_rfc3339(time::system_now()));
    }
    if (seen && parsed->created < seen->created) {
        // A mirror, or a cache on the way, can be behind. The newer list still says what is current.
        term::warn(std::format("the registry at `{}` sent an old list of its files, from {}; using the one from {}",
                               mirror_.value_or(url_), time::format_rfc3339(parsed->created),
                               time::format_rfc3339(seen->created)));
        parsed = std::move(*seen);
    } else if (!seen || *seen != *parsed) {
        if (auto kept = fs::write_file(accepted, **text); !kept) {
            return forward_error(kept);
        }
    }
    list_ = std::move(*parsed);
    list_current_ = !is_http() || fresh_.contains(file);
    if (!allow_cached && expired(*list_)) {
        return fail("the registry at `{}` was last signed on {}, and that expired on {}, so cx can't tell whether "
                    "its files are current: somebody may be holding back newer ones, the registry's maintainers may "
                    "have to publish it again, or this computer's clock is wrong (it says {}); what `cx.lock` has "
                    "still builds",
                    url_, time::format_rfc3339(list_->created), time::format_rfc3339(*list_->expires),
                    time::format_rfc3339(time::system_now()));
    }
    return &*list_;
}

Result<void> Index::adopt_keys(const toml::Table& config) {
    const auto* keys = toml::find(config, "keys");
    if (keys_.empty() || keys == nullptr || !keys->is_array()) {
        return {};
    }
    for (const auto& key : keys->as_array()) {
        auto parsed = key.is_string() ? signing::parse_public_key(key.as_string())
                                      : Result<signing::PublicKey>{fail("not a string")};
        if (!parsed) {
            return fail("`{}/config.toml`: `keys` must hold `ed25519:<base64>` keys", url_);
        }
        if (!std::ranges::contains(keys_, *parsed)) {
            keys_.push_back(*parsed);
        }
    }
    return {};
}

Result<std::optional<std::string>> Index::load_unverified(const std::string& relative, bool allow_cached,
                                                          bool past_caches) {
    if (!is_http()) {
        const auto file = root_ / relative;
        if (!fs::exists(file)) {
            return std::optional<std::string>{};
        }
        return fs::read_file(file).transform([](std::string text) { return std::optional{std::move(text)}; });
    }

    const auto file = cached_index_file(relative);
    const bool cached = fs::exists(file);
    const auto from_cache = [&]() -> Result<std::optional<std::string>> {
        return fs::read_file(file).transform([](std::string text) { return std::optional{std::move(text)}; });
    };
    if (cached && !past_caches && (allow_cached || http::offline() || fresh_.contains(relative))) {
        return from_cache();
    }
    if (http::offline()) {
        return fail_kind(ErrorKind::Network,
                         "`{}` is not in the offline cache of registry `{}`; run once without --offline", relative,
                         url_);
    }

    // Caches on the way keep files by their whole URL; servers of files ignore the query.
    const auto query = past_caches ? std::format("?t={}", time::system_now()) : std::string{};
    auto prepared = this->request(base_ + "/" + relative + query);
    if (!prepared) {
        return forward_error(prepared);
    }
    http::Request request = std::move(*prepared);
    if (cached && !past_caches) {
        const auto meta = read_meta(file);
        request.etag = meta.etag;
        request.last_modified = meta.last_modified;
    }
    auto response = http::get(request);
    if (!response) {
        if (cached) {
            term::warn(std::format("{}; using the cached copy", response.error().message()));
            return from_cache();
        }
        return forward_error(response);
    }
    fresh_.insert(relative);
    if (response->not_modified() && cached) {
        return from_cache();
    }
    if (response->status == 404 || response->status == 410) {
        (void)fs::remove_file(file);
        return std::optional<std::string>{};
    }
    if (!response->ok()) {
        return std::unexpected(status_error(response->status, request.url));
    }
    return write_cache(file, *response).transform([&] { return std::optional{std::move(response->body)}; });
}

Result<const std::vector<IndexVersion>*> Index::parse_and_store(const std::string& name,
                                                                const std::optional<std::string>& text) {
    std::vector<IndexVersion> list;
    if (text) {
        auto parsed = parse_index_file(*text, name, std::format("{}/{}", url_, index_path(name)));
        if (!parsed) {
            return std::unexpected(std::move(parsed).error().with_context(std::format("registry `{}`", url_)));
        }
        auto& all = revisions_.insert_or_assign(name, std::move(*parsed)).first->second;
        each_version(all, [&](std::span<const IndexVersion> revisions) {
            list.push_back(chooser_ ? chooser_(name, revisions) : current_revision(revisions));
        });
    } else {
        revisions_.erase(name);
    }
    for (const auto& s : staged_) {
        if (s.name == name) {
            std::erase_if(list, [&](const IndexVersion& v) { return v.version == s.version.version; });
            list.push_back(s.version);
            std::ranges::sort(list, {}, &IndexVersion::version);
        }
    }
    return &packages_.insert_or_assign(name, std::move(list)).first->second;
}

std::optional<std::reference_wrapper<const StagedPackage>> Index::staged(const std::string& name,
                                                                         const Version& version) const {
    const auto it = std::ranges::find_if(
        staged_, [&](const StagedPackage& s) { return s.name == name && s.version.version == version; });
    return it == staged_.end() ? std::nullopt : std::optional{std::cref(*it)};
}

Result<const std::vector<IndexVersion>*> Index::versions(const std::string& name, bool allow_cached) {
    if (auto it = packages_.find(name); it != packages_.end()) {
        return &it->second;
    }
    return load_text(index_path(name), allow_cached).and_then([&](const std::optional<std::string>& text) {
        return parse_and_store(name, text);
    });
}

Result<const IndexVersion*> Index::find(const std::string& name, std::string_view version, int revision,
                                        bool allow_cached) {
    return versions(name, allow_cached).transform([&](const std::vector<IndexVersion>*) -> const IndexVersion* {
        const auto all = revisions_.find(name);
        if (all == revisions_.end()) {
            return nullptr;
        }
        const auto it = std::ranges::find_if(all->second, [&](const IndexVersion& v) {
            return v.revision == revision && v.version.to_string() == version;
        });
        return it == all->second.end() ? nullptr : &*it;
    });
}

Result<const std::vector<IndexVersion>*> Index::refresh(const std::string& name) {
    const auto relative = index_path(name);
    if (is_http() && fresh_.contains(relative)) {
        return versions(name); // already confirmed with the server during this run
    }
    packages_.erase(name);
    return load_text(relative, false).and_then([&](const std::optional<std::string>& text) {
        return parse_and_store(name, text);
    });
}

void Index::prefetch(const std::vector<std::pair<std::string, bool>>& names_and_allow_cached) {
    // Prefetched files bypass load_text(), so signed indexes are read one by one.
    if (!is_http() || http::offline() || !keys_.empty()) {
        return;
    }
    std::vector<std::string> names;
    std::vector<http::Request> requests;
    for (const auto& [name, allow_cached] : names_and_allow_cached) {
        const auto relative = index_path(name);
        const auto file = cached_index_file(relative);
        if (packages_.contains(name) || fresh_.contains(relative) || (allow_cached && fs::exists(file)) ||
            std::ranges::contains(names, name)) {
            continue;
        }
        auto prepared = this->request(base_ + "/" + relative);
        if (!prepared) {
            return; // a failing credential provider is reported by versions()
        }
        http::Request request = std::move(*prepared);
        if (fs::exists(file)) {
            const auto meta = read_meta(file);
            request.etag = meta.etag;
            request.last_modified = meta.last_modified;
        }
        names.push_back(name);
        requests.push_back(std::move(request));
    }
    if (requests.empty()) {
        return;
    }
    auto responses = http::get_all(requests);
    for (std::size_t i = 0; i < names.size(); ++i) {
        const auto relative = index_path(names[i]);
        const auto file = cached_index_file(relative);
        auto& response = responses[i];
        if (!response) {
            continue; // versions() retries and reports the error
        }
        fresh_.insert(relative);
        std::optional<std::string> text;
        if (response->not_modified() && fs::exists(file)) {
            auto cached = fs::read_file(file);
            if (!cached) {
                continue;
            }
            text = std::move(*cached);
        } else if (response->status == 404 || response->status == 410) {
            (void)fs::remove_file(file);
        } else if (response->ok()) {
            if (!write_cache(file, *response)) {
                continue;
            }
            text = std::move(response->body);
        } else {
            fresh_.erase(relative);
            continue;
        }
        (void)parse_and_store(names[i], text); // a parse error resurfaces when versions() is called
        if (!packages_.contains(names[i])) {
            fresh_.erase(relative);
        }
    }
}

Result<void> Index::load_config(bool allow_cached) {
    return load_text("config.toml", allow_cached).and_then([&](const std::optional<std::string>& text) -> Result<void> {
        if (!text) {
            return fail("`{}` is not a cx registry index (it has no config.toml); a new index needs a `config.toml` "
                        "with `dl = \"archives/{{name}}-{{version}}.tar.gz\"`",
                        url_);
        }
        return toml::parse(*text, url_ + "/config.toml").and_then([&](const toml::Table& config) -> Result<void> {
            const auto* dl = toml::find(config, "dl");
            if (dl == nullptr || !dl->is_string()) {
                return fail("`{}/config.toml` must set `dl` to an archive URL template", url_);
            }
            download_ = dl->as_string();
            // Key rotation: a signed config.toml may name more keys (signed by a trusted one).
            if (auto adopted = adopt_keys(config); !adopted) {
                return adopted;
            }
            if (const auto* api = toml::find(config, "api"); api != nullptr && api->is_string()) {
                api_ = api->as_string();
                // A relative `api` ("api") is relative to an HTTP index's URL (never its mirror's).
                if (!upstream_base_.empty() && api_->find("://") == std::string::npos) {
                    api_ = upstream_base_ + "/" + *api_;
                }
                while (api_->ends_with('/')) {
                    api_->pop_back();
                }
            }
            if (const auto* copies = toml::find(config, "archive-mirror"); copies != nullptr) {
                if (!copies->is_string() || !copies->as_string().contains("://")) {
                    return fail("`{}/config.toml`: `archive-mirror` must be a URL", url_);
                }
                archive_mirror_ = copies->as_string();
                while (archive_mirror_->ends_with('/')) {
                    archive_mirror_->pop_back();
                }
            }
            return {};
        });
    });
}

Result<std::string> Index::download_uncached(const std::string& name, const IndexVersion& version) {
    if (vendored()) {
        return fail("`{}` comes from vendored sources, which `cx verify` can't download again", name);
    }
    auto config = is_http() ? load_config(false) : Result<void>{};
    if (!config) {
        return forward_error(config);
    }
    const auto url = archive_location(name, version);
    if (!http::is_http_url(url)) {
        return fs::read_file(file_url_path(url).value_or(std::filesystem::path{url}));
    }
    auto prepared = request(url);
    if (!prepared) {
        return forward_error(prepared);
    }
    const auto& req = *prepared;
    return http::get(req)
        .and_then([&](const http::Response& response) -> Result<std::string> {
            if (!response.ok()) {
                return std::unexpected(status_error(response.status, req.url));
            }
            return response.body;
        })
        .or_else([&](Error problem) { return read_copy(name, version, std::move(problem)); });
}

Result<std::vector<std::filesystem::path>> Index::fetch_all(const std::vector<ArchiveRequest>& requests) {
    std::vector<std::filesystem::path> dirs;
    if (vendored()) {
        // Already unpacked; only check that nobody edited them.
        for (const auto& [name, version] : requests) {
            dirs.push_back(vendor::registry_dir(vendor_, name, version->version.to_string()));
            if (auto ok = vendor::verify(dirs.back()); !ok) {
                return forward_error(ok);
            }
        }
        return dirs;
    }
    std::vector<std::size_t> missing; // indexes into `requests` with nothing in the cache
    for (std::size_t i = 0; i < requests.size(); ++i) {
        const auto& [name, version] = requests[i];
        if (const auto local = staged(name, version->version)) {
            dirs.push_back(local->get().dir); // unpacked already, and never in the cache
            continue;
        }
        dirs.push_back(extracted_dir(name, *version));
        cache::touch(dirs.back()); // for `cx cache gc`
        cache::touch(cached_archive(name, *version));
        if (!version->overlay.empty()) {
            cache::touch(cached_overlay(name, *version));
        }
        if (!fs::exists(dirs.back() / ".cx-ok") && !fs::exists(cached_archive(name, *version))) {
            missing.push_back(i);
        }
    }
    // The download URL template may have changed since config.toml was cached.
    if (!missing.empty() && is_http() && !http::offline() && !fresh_.contains("config.toml")) {
        if (auto config = load_config(false); !config) {
            return forward_error(config);
        }
    }
    std::vector<std::size_t> to_download;
    std::vector<http::Request> downloads;
    for (const auto i : missing) {
        const auto url = archive_location(requests[i].name, *requests[i].version);
        if (!http::is_http_url(url)) {
            continue; // a local archive: read directly below
        }
        auto prepared = request(url);
        if (!prepared) {
            return forward_error(prepared);
        }
        downloads.push_back(std::move(*prepared));
        to_download.push_back(i);
    }

    // Download what is missing, in parallel, and keep verified archives in the cache.
    if (!downloads.empty()) {
        if (http::offline()) {
            return fail_kind(ErrorKind::Network, "`{}` {} is not in the offline cache; run once without --offline",
                             requests[to_download.front()].name, requests[to_download.front()].version->version);
        }
        for (const auto i : to_download) {
            term::status("Downloading", "{} v{}", requests[i].name, requests[i].version->version);
        }
        auto responses = http::get_all(downloads);
        for (std::size_t k = 0; k < to_download.size(); ++k) {
            const auto& [name, version] = requests[to_download[k]];
            auto& response = responses[k];
            auto stored =
                std::move(response)
                    .and_then([&](http::Response answer) -> Result<std::string> {
                        if (!answer.ok()) {
                            return std::unexpected(status_error(answer.status, downloads[k].url)
                                                       .with_context(std::format("could not download `{}` {}", name,
                                                                                 version->version)));
                        }
                        return verify_checksum(name, *version, answer.body).transform([&] {
                            return std::move(answer.body);
                        });
                    })
                    .or_else([&](Error problem) { return read_copy(name, *version, std::move(problem)); })
                    .and_then([&](const std::string& bytes) {
                        return fs::write_file(cached_archive(name, *version), bytes);
                    });
            if (!stored) {
                return forward_error(stored);
            }
        }
    }

    if (auto overlays = fetch_overlays(requests); !overlays) {
        return forward_error(overlays);
    }

    // Extract everything that is not extracted yet.
    for (std::size_t i = 0; i < requests.size(); ++i) {
        const auto& [name, version] = requests[i];
        const auto& dir = dirs[i];
        if (fs::exists(dir / ".cx-ok") || staged(name, version->version)) {
            continue;
        }
        // Another cx may be unpacking the same version: wait for it, and use what it unpacked.
        auto lock = FileLock::acquire(cache::registry_lock_file(dir), std::format("the registry cache of `{}`", name));
        if (!lock) {
            return forward_error(lock);
        }
        if (fs::exists(dir / ".cx-ok")) {
            continue;
        }
        std::filesystem::path archive = cached_archive(name, *version);
        if (!fs::exists(archive)) {
            const auto url = archive_location(name, *version);
            archive = file_url_path(url).value_or(std::filesystem::path{url});
            term::status("Unpacking", "{} v{}", name, version->version);
        }
        // Local archives are verified on every extraction; downloaded ones were verified above,
        // and are verified again here in case the cache was tampered with.
        auto extracted = fs::read_file(archive).and_then([&](const std::string& bytes) {
            return verify_checksum(name, *version, bytes)
                .and_then([&] { return fs::remove_all(dir); })
                .and_then([&](std::uintmax_t) {
                    return unpack_archive(bytes, dir, *version)
                        .transform_error(context(std::format("could not extract `{}`", archive.string())));
                })
                .and_then([&] { return apply_overlay(name, *version, dir); })
                .and_then([&] { return fs::write_file(dir / ".cx-ok", version->checksum + "\n"); });
        });
        if (!extracted) {
            return forward_error(extracted);
        }
    }
    return dirs;
}

Result<void> Index::fetch_overlays(const std::vector<ArchiveRequest>& requests) {
    if (!is_http()) {
        return {}; // a local index: apply_overlay() reads the files from the index directory
    }
    struct Pending {
        const ArchiveRequest* request;
        std::string file;
        std::string checksum;
        std::filesystem::path cached;
    };
    std::vector<Pending> pending;
    std::vector<http::Request> downloads;
    for (const auto& r : requests) {
        if (r.version->overlay.empty() || fs::exists(extracted_dir(r.name, *r.version) / ".cx-ok")) {
            continue;
        }
        for (const auto& [file, checksum] : r.version->overlay) {
            const auto cached = cached_overlay(r.name, *r.version) / file;
            if (fs::exists(cached)) {
                continue;
            }
            auto prepared = request(std::format("{}/overlays/{}/{}/{}", base_, package_file_name(r.name),
                                                revision_label(*r.version), file));
            if (!prepared) {
                return forward_error(prepared);
            }
            downloads.push_back(std::move(*prepared));
            pending.push_back({&r, file, checksum, cached});
        }
    }
    if (downloads.empty()) {
        return {};
    }
    if (http::offline()) {
        return fail_kind(ErrorKind::Network,
                         "the overlay of `{}` {} is not in the offline cache; run once without --offline",
                         pending.front().request->name, pending.front().request->version->version);
    }
    auto responses = http::get_all(downloads);
    for (std::size_t k = 0; k < pending.size(); ++k) {
        const auto& p = pending[k];
        auto& response = responses[k];
        if (!response) {
            return forward_error(response);
        }
        if (!response->ok()) {
            return std::unexpected(status_error(response->status, downloads[k].url)
                                       .with_context(std::format("could not download the overlay of `{}` {}",
                                                                 p.request->name, p.request->version->version)));
        }
        auto stored =
            verify_overlay(p.request->name, *p.request->version, p.file, p.checksum, response->body).and_then([&] {
                return fs::write_file(p.cached, response->body);
            });
        if (!stored) {
            return forward_error(stored);
        }
    }
    return {};
}

Result<void> Index::apply_overlay(const std::string& name, const IndexVersion& version,
                                  const std::filesystem::path& dir) {
    for (const auto& [file, checksum] : version.overlay) {
        const auto source = is_http() ? cached_overlay(name, version) / file
                                      : root_ / "overlays" / package_file_name(name) / revision_label(version) / file;
        auto applied = fs::read_file(source).and_then([&](const std::string& bytes) {
            // Checked on every extraction, like archives: the cache may have been changed.
            return verify_overlay(name, version, file, checksum, bytes).and_then([&] {
                return fs::write_file(dir / file, bytes);
            });
        });
        if (!applied) {
            return forward_error(applied);
        }
    }
    return {};
}

} // namespace cx::registry

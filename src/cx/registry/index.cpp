#include "cx/registry/index.hpp"

#include "cx/buildsys/cache.hpp"
#include "cx/commands/vendor.hpp"
#include "cx/config/config.hpp"
#include "cx/fetch/http.hpp"
#include "cx/formats/archive.hpp"
#include "cx/formats/sha256.hpp"
#include "cx/formats/toml.hpp"
#include "cx/support/fs.hpp"
#include "cx/support/term.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>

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
    out.language = text("language");
    if (const auto* standard = entry.find("standard"); standard != nullptr && standard->is_integer()) {
        out.standard = static_cast<int>(standard->as_integer());
    }
    out.targets = string_list(entry.find("targets"));
    const auto where = std::format("`{}` {}", name, out.version);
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

} // namespace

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
        std::ranges::sort(list, {}, &IndexVersion::version);
        return list;
    });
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
    if (!v.upstream_version.empty() && v.upstream_version != v.version.to_string()) {
        out += std::format("upstream-version = {}\n", toml::quote(v.upstream_version));
    }
    out += std::format("build = \"{}\"\n", v.cx_package ? "cx" : "cmake");
    out += std::format("checksum = {}\n", toml::quote(v.checksum));
    if (v.build_script) {
        out += "build-script = true\n";
    }
    if (v.language && v.standard) {
        out += std::format("language = {}\nstandard = {}\n", toml::quote(*v.language), *v.standard);
    }
    if (v.yanked) {
        out += "yanked = true\n";
    }
    if (!v.targets.empty()) {
        out += std::format("targets = {}\n", list(v.targets));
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
    return out;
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

Result<Index> Index::open(const std::string& url, std::optional<std::string> name, TokenSource token,
                          std::vector<signing::PublicKey> keys) {
    Index index;
    index.url_ = url;
    index.name_ = std::move(name);
    index.token_source_ = std::move(token);
    index.keys_ = std::move(keys);
    if (http::is_http_url(url)) {
        index.base_ = url;
        while (index.base_.ends_with('/')) {
            index.base_.pop_back();
        }
    } else if (auto path = file_url_path(url)) {
        index.root_ = *path;
    } else if (url.find("://") != std::string::npos) {
        return fail("unsupported registry URL `{}`: use https://, http:// or file://", url);
    } else {
        auto absolute = fs::absolute(url);
        if (!absolute) {
            return forward_error(absolute);
        }
        index.root_ = *absolute;
    }
    auto cache = fs::cache_dir();
    if (!cache) {
        return forward_error(cache);
    }
    index.cache_ = *cache / "registry" / fs::hex(fs::fnv1a(url)).substr(0, 12);

    // From the disk cache if possible: a locked build should not need the network.
    return index.load_config(true).transform([&] { return std::move(index); });
}

Result<Index> Index::open_vendored(const std::string& url, const std::filesystem::path& vendor_dir) {
    Index index;
    index.url_ = url;
    index.vendor_ = vendor_dir;
    index.root_ = vendor_dir / "index";
    return index;
}

std::filesystem::path Index::cached_index_file(const std::string& relative) const {
    return cache_ / "index" / relative;
}

std::filesystem::path Index::extracted_dir(const std::string& name, const Version& version) const {
    return cache_ / "src" / std::format("{}-{}", name, version);
}

std::filesystem::path Index::cached_archive(const std::string& name, const Version& version) const {
    return cache_ / "archives" / std::format("{}-{}.tar.gz", name, version);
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
    if (!is_http() || !http::same_origin(out.url, base_)) {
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
        return Error{std::format("registry `{}` refused `{}` (HTTP {}): {}; run `{}` to store a token", url_, url,
                                 status, token_ && *token_ ? "the token was not accepted" : "it needs a token", login)};
    }
    return Error{std::format("registry `{}` answered HTTP {} for `{}`", url_, status, url)};
}

std::string Index::archive_url(const std::string& name, const Version& version) const {
    return replace_all(replace_all(download_, "{name}", name), "{version}", version.to_string());
}

Result<std::optional<std::string>> Index::load_text(const std::string& relative, bool allow_cached) {
    auto text = load_unverified(relative, allow_cached);
    if (!text || !*text || keys_.empty()) {
        return text;
    }
    // Signed indexes: checked before anything is parsed, cached copies included.
    return load_unverified(relative + ".sig", allow_cached)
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

Result<std::optional<std::string>> Index::load_unverified(const std::string& relative, bool allow_cached) {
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
    if (cached && (allow_cached || http::offline() || fresh_.contains(relative))) {
        return from_cache();
    }
    if (http::offline()) {
        return fail("`{}` is not in the offline cache of registry `{}`; run once without --offline", relative, url_);
    }

    auto prepared = this->request(base_ + "/" + relative);
    if (!prepared) {
        return forward_error(prepared);
    }
    http::Request request = std::move(*prepared);
    if (cached) {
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
        list = std::move(*parsed);
    }
    return &packages_.insert_or_assign(name, std::move(list)).first->second;
}

Result<const std::vector<IndexVersion>*> Index::versions(const std::string& name, bool allow_cached) {
    if (auto it = packages_.find(name); it != packages_.end()) {
        return &it->second;
    }
    return load_text(index_path(name), allow_cached).and_then([&](const std::optional<std::string>& text) {
        return parse_and_store(name, text);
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
            if (const auto* keys = toml::find(config, "keys"); !keys_.empty() && keys != nullptr && keys->is_array()) {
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
            }
            if (const auto* api = toml::find(config, "api"); api != nullptr && api->is_string()) {
                api_ = api->as_string();
                // A relative `api` ("api") is relative to an HTTP index's URL.
                if (is_http() && api_->find("://") == std::string::npos) {
                    api_ = base_ + "/" + *api_;
                }
                while (api_->ends_with('/')) {
                    api_->pop_back();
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
    const auto url = archive_url(name, version.version);
    if (!is_http() && !http::is_http_url(url)) {
        return fs::read_file(file_url_path(url).value_or(root_ / url));
    }
    auto prepared = request(is_http() && url.find("://") == std::string::npos ? base_ + "/" + url : url);
    if (!prepared) {
        return forward_error(prepared);
    }
    const auto& req = *prepared;
    return http::get(req).and_then([&](const http::Response& response) -> Result<std::string> {
        if (!response.ok()) {
            return std::unexpected(status_error(response.status, req.url));
        }
        return response.body;
    });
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
        dirs.push_back(extracted_dir(name, version->version));
        cache::touch(dirs.back()); // for `cx cache gc`
        cache::touch(cached_archive(name, version->version));
        if (!fs::exists(dirs.back() / ".cx-ok") && !fs::exists(cached_archive(name, version->version))) {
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
        const auto url = archive_url(requests[i].name, requests[i].version->version);
        Result<http::Request> prepared = fail("");
        if (is_http() && url.find("://") == std::string::npos) {
            prepared = request(base_ + "/" + url);
        } else if (http::is_http_url(url)) {
            prepared = request(url);
        } else {
            continue; // a local archive: read directly below
        }
        if (!prepared) {
            return forward_error(prepared);
        }
        downloads.push_back(std::move(*prepared));
        to_download.push_back(i);
    }

    // Download what is missing, in parallel, and keep verified archives in the cache.
    if (!downloads.empty()) {
        if (http::offline()) {
            return fail("`{}` {} is not in the offline cache; run once without --offline",
                        requests[to_download.front()].name, requests[to_download.front()].version->version);
        }
        for (const auto i : to_download) {
            term::status("Downloading", "{} v{}", requests[i].name, requests[i].version->version);
        }
        auto responses = http::get_all(downloads);
        for (std::size_t k = 0; k < to_download.size(); ++k) {
            const auto& [name, version] = requests[to_download[k]];
            auto& response = responses[k];
            if (!response) {
                return forward_error(response);
            }
            if (!response->ok()) {
                return std::unexpected(status_error(response->status, downloads[k].url)
                                           .with_context(std::format("could not download `{}` {}", name,
                                                                     version->version)));
            }
            auto stored = verify_checksum(name, *version, response->body).and_then([&] {
                return fs::write_file(cached_archive(name, version->version), response->body);
            });
            if (!stored) {
                return forward_error(stored);
            }
        }
    }

    // Extract everything that is not extracted yet.
    for (std::size_t i = 0; i < requests.size(); ++i) {
        const auto& [name, version] = requests[i];
        const auto& dir = dirs[i];
        if (fs::exists(dir / ".cx-ok")) {
            continue;
        }
        std::filesystem::path archive = cached_archive(name, version->version);
        if (!fs::exists(archive)) {
            const auto url = archive_url(name, version->version);
            archive = file_url_path(url).value_or(root_ / url);
            term::status("Unpacking", "{} v{}", name, version->version);
        }
        // Local archives are verified on every extraction; downloaded ones were verified above,
        // and are verified again here in case the cache was tampered with.
        auto extracted = fs::read_file(archive).and_then([&](const std::string& bytes) {
            return verify_checksum(name, *version, bytes)
                .and_then([&] { return fs::remove_all(dir); })
                .and_then([&](std::uintmax_t) { return fs::create_directories(dir); })
                .and_then([&] {
                    // Archives contain a single top-level directory (<name>-<version>/).
                    return archive::extract_tar_gz(bytes, dir, {.strip_components = 1})
                        .transform_error(context(std::format("could not extract `{}`", archive.string())));
                })
                .and_then([&] { return fs::write_file(dir / ".cx-ok", version->checksum + "\n"); });
        });
        if (!extracted) {
            return forward_error(extracted);
        }
    }
    return dirs;
}

} // namespace cx::registry

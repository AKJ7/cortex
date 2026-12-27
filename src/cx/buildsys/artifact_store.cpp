#include "cx/buildsys/artifact_store.hpp"

#include "cx/config/config.hpp"
#include "cx/fetch/http.hpp"
#include "cx/formats/archive.hpp"
#include "cx/formats/sha256.hpp"
#include "cx/formats/toml.hpp"
#include "cx/registry/index.hpp"
#include "cx/support/fs.hpp"
#include "cx/support/term.hpp"

#include <algorithm>
#include <map>
#include <ranges>

namespace cx::artifact_store {
namespace {

using std::filesystem::path;

constexpr std::string_view kManifest = "cx-artifact.toml";
/// Files in an artifact directory that are local bookkeeping, never stored.
constexpr std::array<std::string_view, 2> kLocalOnly{"cx-artifact.used", ".cx-stored"};

/// The token of the store: that of the registry named `artifact-store`.
const std::optional<std::string> kTokenName{"artifact-store"};

std::string entry_name(const path& dir) { return dir.filename().string() + ".tar.gz"; }

bool is_remote(const std::string& url) { return http::is_http_url(url); }

/// The local directory of a file:// or plain-path store.
path local_root(const std::string& url) { return registry::file_url_path(url).value_or(path{url}); }

Result<std::vector<std::pair<std::string, std::string>>> files_of(const path& dir) {
    std::vector<std::pair<std::string, std::string>> out; // relative path, content
    std::error_code ec;
    std::filesystem::recursive_directory_iterator it{dir, ec};
    for (; !ec && it != std::filesystem::recursive_directory_iterator{}; it.increment(ec)) {
        const auto relative = it->path().lexically_relative(dir).generic_string();
        if (!it->is_regular_file(ec) || std::ranges::contains(kLocalOnly, relative) || relative == kManifest) {
            continue;
        }
        auto content = fs::read_file(it->path());
        if (!content) {
            return forward_error(content);
        }
        out.emplace_back(relative, std::move(*content));
    }
    if (ec) {
        return fail("could not list `{}`: {}", dir.string(), ec.message());
    }
    std::ranges::sort(out);
    return out;
}

/// `path = "sha256:<hex>"` for every file, sorted.
std::string manifest_of(const std::vector<std::pair<std::string, std::string>>& files) {
    std::string out = "[files]\n";
    for (const auto& [name, content] : files) {
        out += std::format("{} = \"sha256:{}\"\n", toml::quote(name), sha256_hex(content));
    }
    return out;
}

http::Request request(const std::string& url, bool with_token) {
    http::Request r{.url = url};
    if (with_token) {
        if (auto token = config::current().token(kTokenName); token && *token) {
            r.token = *token;
        }
    }
    return r;
}

} // namespace

Result<std::optional<Settings>> settings() {
    const auto& c = config::current();
    if (!c.artifact_cache()) {
        return std::optional<Settings>{};
    }
    const auto url = c.artifact_store();
    if (!url) {
        return std::optional<Settings>{};
    }
    Settings out{.url = *url, .write = c.artifact_store_write(), .keys = {}, .signing_key = std::nullopt};
    while (out.url.ends_with('/')) {
        out.url.pop_back();
    }
    for (const auto& text : c.artifact_keys()) {
        auto key = signing::parse_public_key(text);
        if (!key) {
            return fail("`build.artifact-keys`: {}", key.error().message());
        }
        out.keys.push_back(*key);
    }
    if (const auto file = c.artifact_signing_key()) {
        auto key = fs::read_file(*file).and_then([](const std::string& t) { return signing::parse_secret_key(t); });
        if (!key) {
            return fail("could not read `build.artifact-signing-key` `{}`: {}", *file, key.error().message());
        }
        out.signing_key = *key;
    }
    return std::optional{std::move(out)};
}

std::vector<path> listed(const path& build_dir) {
    std::vector<path> out;
    auto text = fs::read_file(build_dir / "cx-artifacts.txt");
    if (!text) {
        return out;
    }
    for (auto part : *text | std::views::split('\n')) {
        std::string line{part.begin(), part.end()};
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (!line.empty()) {
            out.emplace_back(line);
        }
    }
    return out;
}

Result<std::string> pack(const path& dir) {
    return files_of(dir).and_then([&](std::vector<std::pair<std::string, std::string>> files) {
        std::vector<archive::File> entries;
        entries.push_back({.path = std::string{kManifest}, .content = manifest_of(files), .executable = false});
        for (auto& [name, content] : files) {
            entries.push_back({.path = name, .content = std::move(content), .executable = false});
        }
        return archive::tar(std::move(entries)).transform([](const std::string& t) { return archive::gzip(t); });
    });
}

Result<void> unpack(std::string_view entry, const path& dir) {
    const auto tmp = path{dir.string() + ".cx-download"};
    const auto cleanup = [&] { (void)fs::remove_all(tmp); };
    auto unpacked =
        fs::remove_all(tmp)
            .and_then([&](std::uintmax_t) { return fs::create_directories(tmp); })
            .and_then(
                [&] { return archive::extract_tar_gz(entry, tmp, {.limits = config::current().archive_limits()}); })
            .and_then([&] { return toml::parse_file(tmp / kManifest); })
            .and_then([&](const toml::Table& manifest) -> Result<void> {
                const auto* listed_files = toml::find(manifest, "files");
                if (listed_files == nullptr || !listed_files->is_table()) {
                    return fail("the entry has no file list");
                }
                auto actual = files_of(tmp);
                if (!actual) {
                    return forward_error(actual);
                }
                if (actual->size() != listed_files->as_table().size()) {
                    return fail("the entry's files don't match its file list");
                }
                for (const auto& [name, content] : *actual) {
                    const auto* want = toml::find(listed_files->as_table(), name);
                    if (want == nullptr || !want->is_string() || want->as_string() != "sha256:" + sha256_hex(content)) {
                        return fail("`{}` doesn't match its checksum", name);
                    }
                }
                if (!fs::exists(tmp / "cx-artifact.ok")) {
                    return fail("the entry is incomplete (no cx-artifact.ok)");
                }
                return {};
            })
            .and_then([&] { return fs::write_file(tmp / ".cx-stored", ""); }) // it came from the store
            .and_then([&] { return fs::remove_all(dir); })
            .and_then([&](std::uintmax_t) -> Result<void> {
                std::error_code ec;
                std::filesystem::rename(tmp, dir, ec);
                if (ec) {
                    return fail("could not move the artifact into `{}`: {}", dir.string(), ec.message());
                }
                return {};
            });
    cleanup();
    return unpacked;
}

std::size_t fetch(const Settings& s, const std::vector<path>& dirs) {
    std::vector<path> missing;
    for (const auto& dir : dirs) {
        if (!fs::exists(dir / "cx-artifact.ok")) {
            missing.push_back(dir);
        }
    }
    if (missing.empty() || (is_remote(s.url) && http::offline())) {
        return 0;
    }
    // Entries (and signatures) for every missing artifact, in one parallel batch.
    std::vector<std::optional<std::string>> entries(missing.size());
    std::vector<std::optional<std::string>> signatures(missing.size());
    if (is_remote(s.url)) {
        std::vector<http::Request> requests;
        for (const auto& dir : missing) {
            requests.push_back(request(s.url + "/" + entry_name(dir), false));
            if (!s.keys.empty()) {
                requests.push_back(request(s.url + "/" + entry_name(dir) + ".sig", false));
            }
        }
        auto responses = http::get_all(requests);
        const std::size_t step = s.keys.empty() ? 1 : 2;
        bool warned = false;
        for (std::size_t i = 0; i < missing.size(); ++i) {
            for (std::size_t k = 0; k < step; ++k) {
                auto& r = responses[i * step + k];
                if (!r) {
                    if (!warned) {
                        term::warn(std::format("the artifact store `{}` can't be reached ({}); building locally",
                                               s.url, r.error().message()));
                        warned = true;
                    }
                    continue;
                }
                if (r->ok()) {
                    (k == 0 ? entries : signatures)[i] = std::move(r->body);
                }
            }
        }
    } else {
        const auto root = local_root(s.url);
        for (std::size_t i = 0; i < missing.size(); ++i) {
            const auto file = root / entry_name(missing[i]);
            if (auto bytes = fs::exists(file) ? fs::read_file(file) : Result<std::string>{fail("")}; bytes) {
                entries[i] = std::move(*bytes);
            }
            if (auto sig = fs::exists(file.string() + ".sig") ? fs::read_file(file.string() + ".sig")
                                                               : Result<std::string>{fail("")};
                sig) {
                signatures[i] = std::move(*sig);
            }
        }
    }
    std::size_t arrived = 0;
    for (std::size_t i = 0; i < missing.size(); ++i) {
        if (!entries[i]) {
            continue; // not in the store: built locally
        }
        const auto name = missing[i].filename().string();
        if (!s.keys.empty()) {
            if (!signatures[i]) {
                term::warn(std::format("artifact `{}` in the store is not signed; building it locally", name));
                continue;
            }
            if (auto ok = signing::verify(*entries[i], *signatures[i], s.keys, entry_name(missing[i])); !ok) {
                term::warn(std::format("artifact `{}` in the store isn't signed by a key in `build.artifact-keys`; "
                                       "building it locally",
                                       name));
                continue;
            }
        }
        if (auto ok = unpack(*entries[i], missing[i]); !ok) {
            term::warn(std::format("artifact `{}` from the store was refused: {}; building it locally", name,
                                   ok.error().message()));
            continue;
        }
        term::status("Downloaded", "{} (cached artifact)", name);
        ++arrived;
    }
    return arrived;
}

Result<std::size_t> store(const Settings& s, const std::vector<path>& dirs) {
    if (!s.write || (is_remote(s.url) && http::offline())) {
        return std::size_t{0};
    }
    std::size_t stored = 0;
    for (const auto& dir : dirs) {
        if (!fs::exists(dir / "cx-artifact.ok") || fs::exists(dir / ".cx-stored")) {
            continue;
        }
        auto entry = pack(dir);
        if (!entry) {
            return forward_error(entry);
        }
        const auto name = entry_name(dir);
        std::optional<std::string> signature;
        if (s.signing_key) {
            signature = signing::sign(*entry, *s.signing_key);
        }
        Result<void> sent;
        if (is_remote(s.url)) {
            const auto put = [&](const std::string& url, const std::string& body) -> Result<void> {
                auto r = request(url, true);
                r.method = "PUT";
                r.body = body;
                return http::get(r).and_then([&](const http::Response& response) -> Result<void> {
                    if (!response.ok()) {
                        return fail("the artifact store answered HTTP {} for `{}`", response.status, url);
                    }
                    return {};
                });
            };
            // The signature first: a reader that sees the entry can then always verify it.
            sent = signature ? put(s.url + "/" + name + ".sig", *signature) : Result<void>{};
            sent = std::move(sent).and_then([&] { return put(s.url + "/" + name, *entry); });
        } else {
            const auto root = local_root(s.url);
            sent = signature ? fs::write_file(root / (name + ".sig"), *signature) : Result<void>{};
            sent = std::move(sent).and_then([&] { return fs::write_file(root / name, *entry); });
        }
        if (!sent) {
            term::warn(std::format("could not store `{}` in the artifact store: {}", name, sent.error().message()));
            continue;
        }
        (void)fs::write_file(dir / ".cx-stored", "");
        term::status("Uploaded", "{} to the artifact store", dir.filename().string());
        ++stored;
    }
    return stored;
}

} // namespace cx::artifact_store

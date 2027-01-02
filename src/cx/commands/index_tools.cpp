/**
 * @file index_tools.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief `cx index import`, `check`, `bump`, `archives` and `site`; index_init.cpp has `init`, index_lint.cpp
 * `lint`.
 */
#include "cx/commands/index_tools.hpp"

#include "cx/buildsys/provision.hpp"
#include "cx/commands/audit.hpp"
#include "cx/commands/discover.hpp"
#include "cx/config/config.hpp"
#include "cx/fetch/http.hpp"
#include "cx/formats/diff.hpp"
#include "cx/formats/sha256.hpp"
#include "cx/formats/signing.hpp"
#include "cx/formats/toml.hpp"
#include "cx/project/importer.hpp"
#include "cx/project/manifest.hpp"
#include "cx/registry/checks.hpp"
#include "cx/registry/search.hpp"
#include "cx/registry/site.hpp"
#include "cx/support/fs.hpp"
#include "cx/support/lock.hpp"
#include "cx/support/process.hpp"
#include "cx/support/term.hpp"
#include "cx/support/time.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <format>
#include <map>
#include <print>
#include <random>
#include <ranges>
#include <set>
#include <system_error>
#include <thread>
#include <utility>

namespace cx::index_tools {
namespace {

using registry::IndexVersion;
using std::filesystem::path;

/// How many versions bump() tries when it can only guess URLs.
constexpr int kMaxProbes = 50;

/// A new directory in the system's temporary directory, removed with everything in it at the end.
class TempDir {
public:
    static Result<TempDir> create() {
        std::error_code ec;
        const auto base = std::filesystem::weakly_canonical(std::filesystem::temp_directory_path(ec), ec);
        if (ec) {
            return fail("could not find the temporary directory: {}", ec.message());
        }
        std::random_device random;
        auto dir = base / std::format("cx-index-{:08x}{:08x}", random(), random());
        return fs::create_directories(dir).transform([&] { return TempDir{std::move(dir)}; });
    }
    TempDir(TempDir&& other) noexcept : dir_{std::exchange(other.dir_, {})} {}
    TempDir& operator=(TempDir&&) = delete;
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
    ~TempDir() {
        if (!dir_.empty()) {
            (void)fs::remove_all(dir_);
        }
    }

    [[nodiscard]] const path& dir() const { return dir_; }

private:
    explicit TempDir(path dir) : dir_{std::move(dir)} {}
    path dir_;
};

std::string lower(std::string_view text) {
    std::string out;
    for (const char c : text) {
        out += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

/// Every revision of every version in a package's file, none when the index doesn't have it.
Result<std::vector<IndexVersion>> revisions_of(const path& index, const std::string& name) {
    const auto file = index / registry::index_path(name);
    if (!fs::exists(file)) {
        return std::vector<IndexVersion>{};
    }
    return fs::read_file(file).and_then(
        [&](const std::string& text) { return registry::parse_index_file(text, name, file.string()); });
}

/// The same with one entry per version: the revision cx uses.
Result<std::vector<IndexVersion>> versions_of(const path& index, const std::string& name) {
    return revisions_of(index, name).transform(registry::current_revisions);
}

path overlay_dir(const path& index, const std::string& name, const IndexVersion& entry) {
    return index / "overlays" / package_file_name(name) / registry::revision_label(entry);
}

/// Appends an entry (with `notes` above it) to a package's file and writes its overlay files.
Result<void> add_entry(const path& index, const std::string& name, const IndexVersion& entry,
                       const std::map<std::string, std::string>& overlay, const std::vector<std::string>& notes) {
    for (const auto& [file, text] : overlay) {
        if (auto written = fs::write_file(overlay_dir(index, name, entry) / file, text); !written) {
            return written;
        }
    }
    const auto file = index / registry::index_path(name);
    return (fs::exists(file) ? fs::read_file(file) : Result<std::string>{""})
        .and_then([&](std::string text) {
            if (!text.empty()) {
                text += text.ends_with("\n\n") ? "" : (text.ends_with('\n') ? "\n" : "\n\n");
            }
            for (const auto& note : notes) {
                std::string line = note;
                std::ranges::replace_if(line, [](char c) { return static_cast<unsigned char>(c) < 0x20; }, ' ');
                text += "# TODO: " + line + "\n";
            }
            text += registry::serialize_index_version(entry);
            return fs::write_file(file, text);
        })
        .and_then([&] { return registry::update_search_file(index, name); });
}

Result<std::string> download(const std::string& url) {
    term::status("Downloading", "{}", url);
    return http::get({.url = url}).and_then([&](http::Response response) -> Result<std::string> {
        if (!response.ok()) {
            return fail_kind(ErrorKind::Network, "`{}` answered HTTP {}", url, response.status);
        }
        return std::move(response.body);
    });
}

/// The recipe's archive from the first URL that serves it with the recorded hash.
Result<std::pair<std::string, std::string>> download_recipe(const registry::Recipe& recipe) {
    std::optional<Error> first;
    for (const auto& url : recipe.urls) {
        auto bytes = download(url);
        if (bytes) {
            const bool sha256 = !recipe.sha256.empty();
            const auto& expected = sha256 ? recipe.sha256 : recipe.sha512;
            const auto actual = sha256 ? sha256_hex(*bytes) : signing::sha512_hex(*bytes);
            if (actual == expected) {
                return std::pair{url, std::move(*bytes)};
            }
            bytes = expected.empty() ? fail("the recipe records no hash for `{}`", url)
                                     : fail("`{}` doesn't match the recipe's {}: expected {}, got {}", url,
                                            sha256 ? "SHA-256" : "SHA-512", expected, actual);
        }
        if (!first) {
            first = std::move(bytes).error();
        }
    }
    return std::unexpected(first ? std::move(*first) : Error{"the recipe has no URL"});
}

/// The recipe's files and what its patches change, as overlay files.
Result<std::map<std::string, std::string>> make_overlay(const registry::Recipe& recipe, const path& sources,
                                                        std::vector<std::string>& notes) {
    std::set<std::string> changed;
    for (const auto& patch : recipe.patches) {
        const auto name = patch.filename().string();
        const auto text = fs::read_file(patch);
        if (!text) {
            return std::unexpected(text.error());
        }
        // Applied to a copy first: a patch that fails halfway must leave nothing behind.
        auto trial = sources;
        trial += ".trial";
        std::vector<std::string> targets;
        auto applied =
            diff::parse(*text, name).and_then([&](const std::vector<diff::FilePatch>& files) -> Result<void> {
                for (auto file : files) {
                    for (const bool old_side : {false, true}) {
                        auto side = file;
                        (old_side ? side.new_path : side.old_path) = old_side ? side.old_path : side.new_path;
                        if (!side.new_path) {
                            continue; // a new or deleted file has one side
                        }
                        auto target = diff::target_path(side, sources);
                        if (!target) {
                            return forward_error(target);
                        }
                        targets.push_back(std::move(*target));
                    }
                }
                return fs::copy_tree(sources, trial).and_then([&] { return diff::apply_to(files, trial, name); });
            });
        if (applied) {
            applied = fs::remove_all(sources).and_then([&](std::uintmax_t) { return fs::rename(trial, sources); });
            if (!applied) {
                return forward_error(applied);
            }
            changed.insert(targets.begin(), targets.end());
        } else {
            (void)fs::remove_all(trial);
            notes.push_back(std::format("the patch `{}` doesn't apply exactly, so it was left out: {}", name,
                                        applied.error().message()));
        }
    }
    for (const auto& [file, to] : recipe.files) {
        auto written =
            fs::read_file(file).and_then([&](const std::string& t) { return fs::write_file(sources / to, t); });
        if (!written) {
            return forward_error(written);
        }
        changed.insert(to);
    }
    std::map<std::string, std::string> out;
    for (const auto& file : changed) {
        if (!fs::exists(sources / file)) {
            notes.push_back(std::format("a patch removes `{}`, which an overlay can't", file));
            continue;
        }
        auto text = fs::read_file(sources / file);
        if (!text) {
            return forward_error(text);
        }
        out.emplace(file, std::move(*text));
    }
    return out;
}

/// The headers below `dir`, relative to it; only its own files when not `recursive`.
std::vector<std::string> headers_in(const path& dir, bool recursive) {
    static constexpr std::array kExtensions{".h", ".hh", ".hpp", ".hxx"};
    std::vector<std::string> out;
    if (const auto files = fs::list_files(dir, recursive)) {
        for (const auto& file : *files) {
            if (std::ranges::contains(kExtensions, file.extension().string())) {
                if (const auto relative = fs::relative(file, dir)) {
                    out.push_back(relative->generic_string());
                }
            }
        }
    }
    return out;
}

/// `.cx/config.toml` of the check's project: the registry, whose index is signed by `keys`.
std::string consumer_config(const std::string& url, const std::vector<std::string>& keys) {
    std::string list;
    for (const auto& key : keys) {
        list += (list.empty() ? "" : ", ") + toml::quote(key);
    }
    return std::format("[registries.index-check]\nindex = {}\nkeys = [{}]\n", toml::quote(url), list);
}

/// The registry URL a check uses for the index: another one than its users', so that the
/// check has a cache of its own, which it can empty.
Result<std::string> check_url(const CheckOptions& options) {
    if (options.registry) {
        return *options.registry + (options.registry->ends_with('/') ? "." : "/.");
    }
    return fs::absolute(options.index).transform([](const path& dir) {
        auto text = dir.generic_string();
        while (text.size() > 1 && text.ends_with('/')) {
            text.pop_back();
        }
        return text + "/.";
    });
}

/** The features a build of the check asks for, as the rest of its dependency's table. */
struct FeatureSet {
    std::string_view label;
    std::string keys;
};

/// The feature sets to build: the default ones, and with `feature_sets` also none and all of them.
std::vector<FeatureSet> feature_sets(const CheckOptions& options, const IndexVersion& entry) {
    std::vector<FeatureSet> out{{.label = "its default features", .keys = ""}};
    std::string all;
    for (const auto& [feature, _] : entry.features) {
        if (feature != "default") {
            all += (all.empty() ? "" : ", ") + toml::quote(feature);
        }
    }
    if (options.feature_sets && !all.empty()) {
        out.push_back({.label = "no features", .keys = ", default-features = false"});
        out.push_back({.label = "all features", .keys = std::format(", features = [{}]", all)});
    }
    return out;
}

/// The program that uses the package. Its main has parameters, as SDL 2 needs: on Windows, its header renames main.
Result<void> write_consumer(const path& dir, const CheckOptions& options, const IndexVersion& entry,
                            const std::optional<std::string>& header, const FeatureSet& features) {
    const bool c = entry.language == "c";
    const int standard = std::max(c ? 11 : 17, entry.public_standard().value_or(0));
    const auto manifest =
        std::format("[package]\nname = \"cx-index-check\"\nversion = \"0.0.0\"\nlanguage = \"{}\"\nstandard = {}\n\n"
                    "[dependencies]\n{} = {{ version = \"={}\", registry = \"index-check\"{} }}\n",
                    c ? "c" : "c++", standard, toml::format_key(options.name), options.version,
                    features.keys);
    const auto source =
        (header ? std::format("#include <{}>\n\n", *header) : std::string{}) + "int main(int argc, char** argv) {\n    (void)argc;\n    (void)argv;\n    return 0;\n}\n";
    return fs::write_file(dir / "cx.toml", manifest).and_then([&] {
        return fs::write_file(dir / "src" / (c ? "main.c" : "main.cpp"), source);
    });
}

/// Upstream's version text in an entry.
std::string upstream_text(const IndexVersion& entry) {
    return entry.upstream_version.empty() ? entry.version.to_string() : entry.upstream_version;
}

/// Tries the next patch, minor and major versions in the URL's place until none is there.
std::optional<std::string> probe(const IndexVersion& entry) {
    const auto from = upstream_text(entry);
    const auto parts = std::ranges::count(from, '.') + 1;
    if (entry.version.is_prerelease() || parts > 3) {
        return std::nullopt;
    }
    auto current = entry.version;
    std::optional<std::string> found;
    for (int tries = 0; tries < kMaxProbes;) {
        std::vector<Version> next{Version{current.major, current.minor + 1, 0, {}, {}},
                                  Version{current.major + 1, 0, 0, {}, {}}};
        if (parts == 3) {
            next.insert(next.begin(), Version{current.major, current.minor, current.patch + 1, {}, {}});
        }
        bool any = false;
        for (const auto& version : next) {
            ++tries;
            const auto text = parts == 3   ? version.to_string()
                              : parts == 2 ? std::format("{}.{}", version.major, version.minor)
                                           : std::format("{}", version.major);
            const auto url = replace_version(*entry.url, from, text);
            if (!url) {
                return found;
            }
            const auto response = http::get({.url = *url});
            if (response && response->ok()) {
                found = text;
                current = version;
                any = true;
                break;
            }
        }
        if (!any) {
            break;
        }
    }
    return found;
}

/// Upstream's newest version after the entry's, or nullopt.
Result<std::optional<std::string>> find_newer(const std::string& name, const IndexVersion& entry) {
    if (http::offline()) {
        return fail_kind(ErrorKind::Network,
                         "looking for a newer release of `{}` needs the network; run without "
                         "`--offline`, or give it with `--version`",
                         name);
    }
    const auto pattern = upstream_pattern(*entry.url, upstream_text(entry));
    if (!pattern.repository) {
        return probe(entry);
    }
    return process::run({"git", "ls-remote", "--tags", "--refs", *pattern.repository},
                        {.capture_stdout = true, .env = {{"GIT_TERMINAL_PROMPT", "0"}}})
        .and_then([&](const process::Output& out) -> Result<std::optional<std::string>> {
            if (!out.ok()) {
                return fail_kind(ErrorKind::Network, "could not list the tags of `{}`", *pattern.repository);
            }
            return newest_tag(out.stdout_text, pattern, entry.version);
        });
}

/// The overlay of an entry for the version after it: the same files, with `package.version` moved on.
Result<std::map<std::string, std::string>> next_overlay(const path& index, const std::string& name,
                                                        const IndexVersion& entry, const Version& version) {
    std::map<std::string, std::string> out;
    for (const auto& [file, _] : entry.overlay) {
        auto text = fs::read_file(overlay_dir(index, name, entry) / file);
        if (!text) {
            return forward_error(text);
        }
        if (file == kManifestName) {
            const auto from = std::format("\nversion = \"{}\"", entry.version);
            if (const auto at = text->find(from); at != std::string::npos) {
                text->replace(at, from.size(), std::format("\nversion = \"{}\"", version));
            }
        }
        out.emplace(file, std::move(*text));
    }
    return out;
}

} // namespace

Result<Imported> import(const path& index, const registry::Recipe& recipe, bool dry_run) {
    if (recipe.system) {
        term::note(std::format("`{0}` stands for a library of the system, so an index has nothing to list; packages "
                               "that need it declare `{0} = {{ system = true }}`",
                               recipe.name));
        return Imported::System;
    }
    auto versions = versions_of(index, recipe.name);
    if (!versions) {
        return forward_error(versions);
    }
    if (std::ranges::contains(*versions, recipe.entry.version, &IndexVersion::version)) {
        term::status("Skipping", "{} v{} (already in the index)", recipe.name, recipe.entry.version);
        return Imported::Present;
    }
    auto archive = download_recipe(recipe);
    if (!archive) {
        return forward_error(archive);
    }
    auto entry = recipe.entry;
    auto notes = recipe.notes;
    entry.url = archive->first;
    entry.checksum = "sha256:" + sha256_hex(archive->second);
    entry.published = time::now();
    auto temp = TempDir::create();
    if (!temp) {
        return forward_error(temp);
    }
    const auto sources = temp->dir() / "sources";
    auto overlay = registry::unpack_archive(archive->second, sources, entry).and_then([&] {
        return make_overlay(recipe, sources, notes);
    });
    if (!overlay) {
        return forward_error(overlay);
    }
    for (const auto& [file, text] : *overlay) {
        entry.overlay[file] = "sha256:" + sha256_hex(text);
    }
    if (!fs::exists(sources / "CMakeLists.txt") && !entry.overlay.contains("CMakeLists.txt")) {
        notes.emplace_back("the sources have no top-level CMakeLists.txt; the entry needs an overlay with one, or "
                           "with a cx.toml");
    }
    for (const auto& note : notes) {
        term::note(std::format("{} v{}: {}", recipe.name, entry.version, note));
    }
    if (dry_run) {
        std::print("{}", registry::serialize_index_version(entry));
        return Imported::Added;
    }
    return add_entry(index, recipe.name, entry, *overlay, notes).transform([&] {
        term::status("Added", "{} v{} to the index", recipe.name, entry.version);
        return Imported::Added;
    });
}

std::optional<std::string> main_header(const std::vector<std::string>& files, std::string_view name) {
    const auto plain = [](std::string_view text) {
        std::string out;
        for (const char c : lower(text)) {
            if (std::isalnum(static_cast<unsigned char>(c)) != 0) {
                out += c;
            }
        }
        return out;
    };
    std::set<std::string> names{plain(package_base_name(name))};
    const auto base = *names.begin();
    if (base.starts_with("lib") && base.size() > 3) {
        names.insert(base.substr(3)); // libpng -> png.h
    }
    if (const auto end = base.find_last_not_of("0123456789"); end != std::string::npos && end + 1 < base.size()) {
        names.insert(base.substr(0, end + 1)); // catch2 -> catch.hpp
    }
    std::vector<std::string> top;
    std::optional<std::string> nested;
    for (const auto& file : files) {
        const path p{file};
        const bool named = names.contains(plain(p.stem().string()));
        const auto depth = std::ranges::count(file, '/');
        if (named && depth == 0) {
            return file; // <zlib.h>
        }
        if (named && depth == 1 && !nested) {
            nested = file; // <spdlog/spdlog.h>
        }
        if (depth == 0) {
            top.push_back(file);
        }
    }
    if (nested) {
        return nested;
    }
    return top.size() == 1 ? std::optional{top.front()} : std::nullopt;
}

Result<bool> check(const CheckOptions& options) {
    const auto platform = options.target.value_or(std::string{provision::host_platform().value_or("unknown")});
    auto self = process::current_executable();
    auto temp = TempDir::create();
    auto url = check_url(options);
    if (!self || !temp || !url) {
        return std::unexpected(!self ? self.error() : !temp ? temp.error() : url.error());
    }
    // The archive and overlay are fetched and checked anew, and nothing stays in the cache.
    std::vector<signing::PublicKey> keys;
    for (const auto& text : options.keys) {
        auto key = signing::parse_public_key(text);
        if (!key) {
            return forward_error(key);
        }
        keys.push_back(*key);
    }
    auto index = registry::Index::open(*url, "index-check", {}, std::move(keys));
    if (!index) {
        return forward_error(index);
    }
    // Checks of the same index share this cache, so another cx that runs one has to finish first.
    auto lock = FileLock::acquire(index->cache_directory().string() + ".check.lock", "the cache of `cx index check`");
    if (!lock) {
        return forward_error(lock);
    }
    if (auto emptied = fs::remove_all(index->cache_directory()); !emptied) {
        return forward_error(emptied);
    }
    auto versions = options.registry ? index->versions(options.name).transform([](const auto* list) { return *list; })
                                     : versions_of(options.index, options.name);
    if (!versions) {
        return forward_error(versions);
    }
    const auto entry = std::ranges::find(*versions, options.version, &IndexVersion::version);
    if (entry == versions->end()) {
        return fail("`{}` {} is not in the index `{}`", options.name, options.version,
                    options.registry.value_or(options.index.string()));
    }
    term::status("Checking", "{} v{} on {}", options.name, options.version, platform);
    std::optional<std::string> header = options.header ? options.header : entry->header;
    auto sources = index->fetch(options.name, *entry);
    if (!sources && options.registry && sources.error().kind() == ErrorKind::Network) {
        return forward_error(sources); // says nothing about the package
    }
    if (sources && !header) {
        header = main_header(headers_in(*sources / "include", true), options.name);
        if (!header) {
            header = main_header(headers_in(*sources, false), options.name);
        }
        if (!header) {
            term::note(
                std::format("cx can't tell which header of `{}` to include, so the check only links it; name one "
                            "with `header` in its entry, or with `--header`",
                            options.name));
        }
    }
    if (header && header->empty()) {
        header.reset();
    }
    const auto dir = temp->dir() / "check";
    if (auto written = fs::write_file(dir / ".cx" / "config.toml", consumer_config(*url, options.keys)); !written) {
        return forward_error(written);
    }
    std::vector<std::pair<std::string, std::string>> env{{"CX_REGISTRY_INDEX_CHECK", *url},
                                                         {"CX_ARTIFACT_CACHE", "false"},
                                                         {"CX_ARTIFACT_STORE", ""},
                                                         {"CX_VENDOR", ""}};
    for (const auto& variable : options.hidden_variables) {
        env.emplace_back(variable, "");
    }
    bool ok = sources.has_value();
    if (!ok) {
        term::warn(sources.error().message());
    }
    const auto sets = feature_sets(options, *entry);
    for (const auto& set : sets) {
        if (!ok) {
            break;
        }
        if (auto written = write_consumer(dir, options, *entry, header, set); !written) {
            return forward_error(written);
        }
        if (sets.size() > 1) {
            term::status("Checking", "{} v{} with {}", options.name, options.version, set.label);
        }
        for (const auto& profile : options.profiles) {
            if (!ok) {
                break;
            }
            std::vector<std::string> argv{self->string(), "build", "--profile", profile};
            if (options.target) {
                argv.insert(argv.end(), {"--target", *options.target});
            }
            auto built = process::run(argv, {.cwd = dir, .stdout_to_stderr = true, .env = env});
            if (!built) {
                return forward_error(built);
            }
            ok = built->ok();
        }
    }
    (void)fs::remove_all(index->cache_directory());
    if (options.record && !options.registry) {
        auto recorded = registry::record_check(options.index, {.name = options.name,
                                                               .version = options.version.to_string(),
                                                               .platform = platform,
                                                               .ok = ok,
                                                               .checked = time::now()});
        if (!recorded) {
            return forward_error(recorded);
        }
    }
    if (ok) {
        term::status("Passed", "{} v{} on {}", options.name, options.version, platform);
    }
    return ok;
}

Result<std::map<std::string, std::vector<IndexVersion>>> versions_at(const path& index, const std::string& since) {
    const auto git = [&](std::vector<std::string> args) {
        args.insert(args.begin(), {"git", "-C", index.string()});
        return process::run(args, {.capture_stdout = true, .silence_stderr = true});
    };
    auto base = git({"merge-base", "--end-of-options", since, "HEAD"});
    if (!base) {
        return forward_error(base);
    }
    if (!base->ok()) {
        return fail("git doesn't know `{}` in `{}`, or it has no commit in common with the current branch; in CI, "
                    "check out the whole history (`fetch-depth: 0`)",
                    since, index.string());
    }
    auto commit = base->stdout_text;
    commit.erase(commit.find_last_not_of("\r\n") + 1);
    auto files = git({"ls-tree", "-r", "-z", "--name-only", commit});
    if (!files) {
        return forward_error(files);
    }
    constexpr std::string_view kScopes = "scopes/";
    std::map<std::string, std::vector<IndexVersion>> out;
    for (const auto part : files->stdout_text | std::views::split('\0')) {
        const std::string file{part.begin(), part.end()};
        const auto name = file.starts_with(kScopes) ? file.substr(kScopes.size()) : file.substr(file.rfind('/') + 1);
        if (!is_valid_package_name(name) || registry::index_path(name) != file) {
            continue;
        }
        auto text = git({"show", std::format("{}:./{}", commit, file)});
        if (!text) {
            return forward_error(text);
        }
        auto versions =
            registry::parse_index_file(text->stdout_text, name, std::format("{}:{}", since, file));
        if (!versions) {
            return forward_error(versions);
        }
        out.emplace(name, std::move(*versions));
    }
    return out;
}

Result<std::vector<Subject>> changed_versions(const path& index, const std::string& since,
                                              const cfg::Platform& platform) {
    auto before = versions_at(index, since);
    if (!before) {
        return forward_error(before);
    }
    auto packages = registry::collect_packages(index);
    if (!packages) {
        return forward_error(packages);
    }
    std::vector<Subject> out;
    for (const auto& package : *packages) {
        const auto& old = (*before)[package.name];
        for (const auto& version : package.versions) {
            const auto was = std::ranges::find_if(old, [&](const IndexVersion& v) {
                return v.version == version.version && v.revision == version.revision;
            });
            if (was != old.end()) {
                if (registry::serialize_index_version(*was) == registry::serialize_index_version(version)) {
                    continue;
                }
                if (was->checksum != version.checksum) {
                    term::warn(std::format("the archive of `{}` {} changed, but projects have its checksum in their "
                                           "`cx.lock`; keep it, and add a revision with `cx index revise`",
                                           package.name, version.version));
                }
            }
            if (version.yanked) {
                continue;
            }
            if (!registry::builds_on(version, platform)) {
                term::note(std::format("`{}` {} doesn't list this platform in `platforms`, so it isn't built here",
                                       package.name, version.version));
                continue;
            }
            out.push_back({.name = package.name, .version = version.version});
        }
    }
    return out;
}

Result<std::vector<Subject>> newest_versions(const path& index, const cfg::Platform& platform) {
    return registry::collect_packages(index).transform([&](const std::vector<registry::SitePackage>& packages) {
        std::vector<Subject> out;
        for (const auto& package : packages) {
            const auto newest = registry::search_entry(package.name, package.versions);
            for (const auto& version : package.versions) {
                if (newest && version.version.to_string() == newest->version && !version.yanked &&
                    registry::builds_on(version, platform)) {
                    out.push_back({.name = package.name, .version = version.version});
                }
            }
        }
        return out;
    });
}

Result<std::vector<Subject>> dependents_of(const path& index, const std::vector<Subject>& subjects,
                                           const cfg::Platform& platform) {
    std::set<std::string> names;
    for (const auto& subject : subjects) {
        names.insert(subject.name);
    }
    return newest_versions(index, platform).and_then([&](std::vector<Subject> all) -> Result<std::vector<Subject>> {
        std::vector<Subject> out;
        for (auto& candidate : all) {
            auto versions = versions_of(index, candidate.name);
            if (!versions) {
                return forward_error(versions);
            }
            const auto entry = std::ranges::find(*versions, candidate.version, &IndexVersion::version);
            if (!names.contains(candidate.name) && entry != versions->end() &&
                std::ranges::any_of(entry->dependencies, [&](const auto& dep) { return names.contains(dep.name); })) {
                out.push_back(std::move(candidate));
            }
        }
        return out;
    });
}

Result<std::vector<Subject>> parse_pending(std::string_view text, std::string_view origin) {
    return toml::parse(text, origin).and_then([&](const toml::Table& doc) -> Result<std::vector<Subject>> {
        std::vector<Subject> out;
        const auto* list = toml::find(doc, "version");
        if (list == nullptr) {
            return out;
        }
        if (!list->is_array()) {
            return fail("in `{}`: expected `[[version]]` tables", origin);
        }
        for (const auto& item : list->as_array()) {
            const auto* name = item.is_table() ? toml::find(item.as_table(), "name") : nullptr;
            const auto* version = item.is_table() ? toml::find(item.as_table(), "version") : nullptr;
            if (name == nullptr || !name->is_string() || !is_valid_package_name(name->as_string()) ||
                version == nullptr || !version->is_string()) {
                return fail("in `{}`: a `[[version]]` needs a package's `name` and a `version`", origin);
            }
            auto parsed = Version::parse(version->as_string());
            if (!parsed) {
                return forward_error(parsed);
            }
            out.push_back({.name = name->as_string(), .version = std::move(*parsed)});
        }
        return out;
    });
}

Result<std::size_t> check_pending(const WorkerOptions& options) {
    const auto& config = config::current();
    const auto registry = config::registry_name(options.registry);
    auto url = registry::registry_url(options.registry);
    if (!url) {
        return forward_error(url);
    }
    auto index = discover::open_index(*url, options.registry);
    if (!index) {
        return forward_error(index);
    }
    if (!index->api()) {
        return fail("the registry `{}` has no `api`, so it keeps no list of versions to check; `cx index check "
                    "--record` checks the entries of an index directory",
                    registry);
    }
    // Without a working compiler every package would be reported as broken.
    const auto self = process::current_executable();
    auto temp = TempDir::create();
    if (!self || !temp) {
        return std::unexpected(!self ? self.error() : temp.error());
    }
    const std::vector<std::string> secrets{config::token_variable(std::nullopt),
                                           config::token_variable(options.registry)};
    auto proven = fs::write_file(temp->dir() / "cx.toml", "[package]\nname = \"cx-index-check\"\n")
                      .and_then([&] { return fs::write_file(temp->dir() / "src" / "main.cpp", "int main() {}\n"); })
                      .and_then([&] {
                          std::vector<std::string> argv{self->string(), "-q", "build"};
                          if (options.target) {
                              argv.insert(argv.end(), {"--target", *options.target});
                          }
                          return process::run(argv, {.cwd = temp->dir(), .stdout_to_stderr = true});
                      });
    if (!proven) {
        return forward_error(proven);
    }
    if (!proven->ok()) {
        return fail_kind(ErrorKind::Build, "this machine can't build an empty program, so it can't check packages");
    }
    const auto platform = options.target.value_or(std::string{provision::host_platform().value_or("unknown")});
    const auto pending_url =
        std::format("{}/v1/checks/pending?platform={}", *index->api(), registry::url_encode(platform));
    const auto send = [&](http::Request request) -> Result<http::Response> {
        return http::get(request).and_then([&](http::Response response) -> Result<http::Response> {
            if (response.status == 401 || response.status == 403) {
                return fail_kind(ErrorKind::Network,
                                 "the registry `{}` refused: {}; checking needs a token without a user and with the "
                                 "scope `check` (`cx-registry token add <ROOT> <NAME> --scope check`)",
                                 registry, response.body);
            }
            if (!response.ok()) {
                return std::unexpected(index->status_error(response.status, request.url));
            }
            return response;
        });
    };
    std::size_t checked = 0;
    while (true) {
        std::set<std::pair<std::string, std::string>> tried;
        while (true) {
            auto pending = index->api_request(pending_url).and_then(send).and_then([&](const http::Response& response) {
                return parse_pending(response.body, pending_url);
            });
            if (!pending) {
                if (!options.every || pending.error().kind() != ErrorKind::Network) {
                    return forward_error(pending);
                }
                term::warn(pending.error().message()); // the server may be restarting
                break;
            }
            std::erase_if(*pending, [&](const Subject& subject) {
                return !tried.emplace(subject.name, subject.version.to_string()).second;
            });
            if (pending->empty()) {
                break;
            }
            for (const auto& subject : *pending) {
                const auto ok = check({.registry = *url,
                                       .keys = config.keys(options.registry),
                                       .name = subject.name,
                                       .version = subject.version,
                                       .profiles = options.profiles,
                                       .target = options.target,
                                       .hidden_variables = secrets});
                if (!ok) {
                    term::warn(std::format("`{}` {} could not be checked: {}", subject.name, subject.version,
                                           ok.error().message()));
                    continue;
                }
                auto reported = index
                                    ->api_request(std::format("{}/v1/packages/{}/{}/check", *index->api(), subject.name,
                                                              registry::url_encode(subject.version.to_string())))
                                    .and_then([&](http::Request request) {
                                        request.method = "PUT";
                                        request.content_type = "application/toml";
                                        request.body =
                                            std::format("platform = {}\nok = {}\n", toml::quote(platform), *ok);
                                        return send(std::move(request));
                                    });
                if (!reported) {
                    if (!options.every) {
                        return forward_error(reported);
                    }
                    term::warn(reported.error().message());
                    continue;
                }
                term::status("Recorded", "{} v{} {} on {}", subject.name, subject.version, *ok ? "builds" : "fails",
                             platform);
                ++checked;
            }
        }
        if (!options.every) {
            return checked;
        }
        std::this_thread::sleep_for(std::chrono::seconds{*options.every});
    }
}

Result<std::vector<std::string>> upstream_packages(const path& index) {
    return registry::collect_packages(index).transform([](const std::vector<registry::SitePackage>& packages) {
        std::vector<std::string> out;
        for (const auto& package : packages) {
            const auto& url = package.versions.back().url;
            if (url && url->contains("://")) {
                out.push_back(package.name);
            }
        }
        return out;
    });
}

UpstreamPattern upstream_pattern(std::string_view url, std::string_view version) {
    UpstreamPattern out;
    constexpr std::string_view kGitHub = "https://github.com/";
    constexpr std::string_view kGitLab = "https://gitlab.com/";
    std::string_view tag;
    if (url.starts_with(kGitHub)) {
        const auto rest = url.substr(kGitHub.size());
        const auto owner = rest.find('/');
        const auto repo = owner == std::string_view::npos ? owner : rest.find('/', owner + 1);
        if (repo == std::string_view::npos) {
            return out;
        }
        out.repository = std::string{url.substr(0, kGitHub.size() + repo)};
        tag = rest.substr(repo + 1);
        constexpr std::string_view kRelease = "releases/download/";
        if (tag.starts_with(kRelease)) {
            tag.remove_prefix(kRelease.size());
            tag = tag.substr(0, tag.rfind('/'));
        } else {
            for (std::string_view prefix : {"archive/refs/tags/", "archive/"}) {
                if (tag.starts_with(prefix)) {
                    tag.remove_prefix(prefix.size());
                    break;
                }
            }
            for (std::string_view extension : {".tar.gz", ".zip"}) {
                if (tag.ends_with(extension)) {
                    tag.remove_suffix(extension.size());
                }
            }
        }
    } else if (url.starts_with(kGitLab)) {
        constexpr std::string_view kArchive = "/-/archive/";
        const auto at = url.find(kArchive);
        if (at == std::string_view::npos) {
            return out;
        }
        out.repository = std::string{url.substr(0, at)};
        tag = url.substr(at + kArchive.size());
        tag = tag.substr(0, tag.rfind('/'));
    } else {
        return out;
    }
    const auto at = version.empty() ? std::string_view::npos : tag.find(version);
    if (at == std::string_view::npos) {
        out.repository.reset(); // a commit, or a tag that says something else
        return out;
    }
    out.tag_prefix = tag.substr(0, at);
    out.tag_suffix = tag.substr(at + version.size());
    return out;
}

std::optional<std::string> newest_tag(std::string_view ls_remote, const UpstreamPattern& pattern, const Version& than) {
    constexpr std::string_view kTags = "refs/tags/";
    std::optional<std::pair<Version, std::string>> best;
    for (const auto part : ls_remote | std::views::split('\n')) {
        std::string_view line{part.begin(), part.end()};
        const auto at = line.find(kTags);
        if (at == std::string_view::npos) {
            continue;
        }
        line.remove_prefix(at + kTags.size());
        if (line.ends_with('\r')) {
            line.remove_suffix(1);
        }
        if (!line.starts_with(pattern.tag_prefix) || !line.ends_with(pattern.tag_suffix) ||
            line.size() <= pattern.tag_prefix.size() + pattern.tag_suffix.size()) {
            continue;
        }
        line.remove_prefix(pattern.tag_prefix.size());
        line.remove_suffix(pattern.tag_suffix.size());
        if (std::isdigit(static_cast<unsigned char>(line.front())) == 0) {
            continue;
        }
        const auto semver = importer::semver_of(line);
        if (!semver) {
            continue;
        }
        if (auto version = Version::parse(*semver);
            version && !version->is_prerelease() && than < *version && (!best || best->first < *version)) {
            best = {std::move(*version), std::string{line}};
        }
    }
    return best ? std::optional{best->second} : std::nullopt;
}

std::optional<std::string> replace_version(std::string_view text, std::string_view from, std::string_view to) {
    std::string out;
    bool replaced = false;
    const auto digit = [](char c) { return c >= '0' && c <= '9'; };
    std::array<std::pair<std::string, std::string>, 3> forms;
    for (std::size_t i = 0; const char separator : {'.', '_', '-'}) {
        forms[i] = {std::string{from}, std::string{to}};
        std::ranges::replace(forms[i].first, '.', separator);
        std::ranges::replace(forms[i].second, '.', separator);
        ++i;
    }
    for (std::size_t i = 0; i < text.size();) {
        const auto rest = text.substr(i);
        const auto form = std::ranges::find_if(forms, [&](const auto& f) {
            // "1.2" isn't in "11.2" or "1.23".
            return !f.first.empty() && rest.starts_with(f.first) && (i == 0 || !digit(text[i - 1])) &&
                   (rest.size() == f.first.size() || !digit(rest[f.first.size()]));
        });
        if (form == forms.end()) {
            out += text[i++];
            continue;
        }
        out += form->second;
        i += form->first.size();
        replaced = true;
    }
    return replaced ? std::optional{out} : std::nullopt;
}

Result<std::optional<Version>> bump(const BumpOptions& options) {
    const auto& name = options.name;
    auto versions = versions_of(options.index, name);
    if (!versions) {
        return forward_error(versions);
    }
    if (versions->empty()) {
        return fail("`{}` is not in the index `{}`; add it with `cx index import`", name, options.index.string());
    }
    const auto& latest = versions->back();
    if (!latest.url || !latest.url->contains("://")) {
        return fail("`{}` {} has no upstream `url` to find newer releases with", name, latest.version);
    }
    const auto from = upstream_text(latest);
    auto upstream = options.version ? Result<std::optional<std::string>>{options.version} : find_newer(name, latest);
    if (!upstream) {
        return forward_error(upstream);
    }
    if (!*upstream) {
        term::status("Unchanged", "{} v{} is upstream's newest release", name, latest.version);
        return std::nullopt;
    }
    const auto& to = **upstream;
    const auto semver = importer::semver_of(to);
    if (!semver) {
        return fail("`{}` has no semver equivalent", to);
    }
    auto version = Version::parse(*semver);
    if (!version) {
        return forward_error(version);
    }
    if (std::ranges::contains(*versions, *version, &IndexVersion::version)) {
        return fail("`{}` {} is in the index already", name, *version);
    }
    const auto url = replace_version(*latest.url, from, to);
    if (!url) {
        return fail("the archive of `{}` {} is `{}`, which doesn't name the version; add {} by hand", name,
                    latest.version, *latest.url, to);
    }
    auto archive = download(*url);
    auto overlay = next_overlay(options.index, name, latest, *version);
    if (!archive || !overlay) {
        return std::unexpected(!archive ? archive.error() : overlay.error());
    }
    auto entry = latest;
    entry.version = *version;
    entry.revision = 1;
    entry.upstream_version = to;
    entry.url = *url;
    entry.checksum = "sha256:" + sha256_hex(*archive);
    entry.published = time::now();
    entry.yanked = false;
    entry.binaries.clear(); // the old version's programs
    if (entry.strip_prefix) {
        entry.strip_prefix = replace_version(*entry.strip_prefix, from, to).value_or(*entry.strip_prefix);
    }
    for (const auto& [file, text] : *overlay) {
        entry.overlay[file] = "sha256:" + sha256_hex(text);
    }
    if (options.dry_run) {
        std::print("{}", registry::serialize_index_version(entry));
        return *version;
    }
    const auto file = options.index / registry::index_path(name);
    const auto before = fs::read_file(file);
    if (!before) {
        return std::unexpected(before.error());
    }
    auto added = add_entry(options.index, name, entry, *overlay, {}).and_then([&]() -> Result<void> {
        if (!options.check) {
            return {};
        }
        return check({.index = options.index, .name = name, .version = *version})
            .and_then([&](bool ok) -> Result<void> {
                if (!ok) {
                    return fail_kind(ErrorKind::Build,
                                     "`{}` {} doesn't build, so it was not added; `--no-check` adds it anyway, to fix "
                                     "its entry by hand",
                                     name, *version);
                }
                return {};
            });
    });
    if (!added) {
        (void)fs::write_file(file, *before);
        (void)fs::remove_all(overlay_dir(options.index, name, entry));
        (void)registry::update_search_file(options.index, name);
        return forward_error(added);
    }
    if (!overlay->empty()) {
        term::note(std::format("the overlay of `{}` {} was copied from {}; check that it still fits", name, *version,
                               latest.version));
    }
    term::status("Added", "{} v{} (was v{})", name, *version, latest.version);
    return *version;
}

Result<int> revise(const path& index, const std::string& name, const std::optional<std::string>& version) {
    auto all = revisions_of(index, name);
    if (!all) {
        return forward_error(all);
    }
    const auto current = registry::current_revisions(*all);
    const auto chosen =
        version
            ? std::ranges::find_if(current, [&](const IndexVersion& v) { return v.version.to_string() == *version; })
            : (current.empty() ? current.end() : std::prev(current.end()));
    if (chosen == current.end()) {
        return fail("`{}`{} is not in the index `{}`", name, version ? " " + *version : "", index.string());
    }
    auto entry = *chosen;
    auto overlay = next_overlay(index, name, entry, entry.version);
    if (!overlay) {
        return forward_error(overlay);
    }
    for (const auto& v : *all) {
        if (v.version == entry.version) {
            entry.revision = std::max(entry.revision, v.revision + 1);
        }
    }
    entry.published = time::now();
    entry.yanked = false;
    return add_entry(index, name, entry, *overlay, {}).transform([&] {
        term::status("Added", "{} v{} revision {}, a copy of revision {}", name, entry.version, entry.revision,
                     chosen->revision);
        term::note(
            std::format("make the repair in the new entry in `{}`{}, then run `cx index check {}@{}`",
                        (index / registry::index_path(name)).string(),
                        overlay->empty() ? "" : std::format(" and `{}`", overlay_dir(index, name, entry).string()),
                        name, entry.version));
        return entry.revision;
    });
}

Result<ArchiveReport> archives(const path& index, const std::optional<path>& out) {
    if (http::offline()) {
        return fail_kind(ErrorKind::Network, "looking at upstream's archives needs the network; run without `--offline`");
    }
    auto packages = registry::collect_packages(index);
    if (!packages) {
        return forward_error(packages);
    }
    struct Item {
        std::string label;
        std::string url;
        std::string sha256;
    };
    ArchiveReport report;
    std::vector<Item> items;
    std::set<std::string> seen;
    constexpr std::string_view kSha256 = "sha256:";
    for (const auto& package : *packages) {
        for (const auto& version : package.revisions) {
            if (version.yanked || !version.url || !http::is_http_url(*version.url) ||
                !version.checksum.starts_with(kSha256) || !seen.insert(version.checksum).second) {
                continue;
            }
            auto sha256 = version.checksum.substr(kSha256.size());
            if (out && fs::exists(*out / "archives" / sha256)) {
                ++report.good;
                continue;
            }
            items.push_back({.label = std::format("`{}` {}", package.name, version.version),
                             .url = *version.url,
                             .sha256 = std::move(sha256)});
        }
    }
    // A few at a time: archives can be large.
    constexpr std::size_t kBatch = 8;
    for (std::size_t begin = 0; begin < items.size(); begin += kBatch) {
        const auto count = std::min(kBatch, items.size() - begin);
        std::vector<http::Request> requests;
        for (std::size_t i = 0; i < count; ++i) {
            term::status("Downloading", "{}", items[begin + i].url);
            requests.push_back({.url = items[begin + i].url});
        }
        auto responses = http::get_all(requests);
        for (std::size_t i = 0; i < count; ++i) {
            const auto& item = items[begin + i];
            const auto& response = responses[i];
            if (!response) {
                report.problems.push_back(std::format("{}: {}", item.label, response.error().message()));
            } else if (!response->ok()) {
                report.problems.push_back(
                    std::format("{}: `{}` answered HTTP {}", item.label, item.url, response->status));
            } else if (const auto actual = sha256_hex(response->body); actual != item.sha256) {
                report.problems.push_back(std::format("{}: `{}` changed: the index says {}, the archive is {}",
                                                      item.label, item.url, item.sha256, actual));
            } else {
                if (out) {
                    if (auto written = fs::write_file(*out / "archives" / item.sha256, response->body); !written) {
                        return forward_error(written);
                    }
                }
                ++report.good;
            }
        }
    }
    return report;
}

Result<std::size_t> site(const SiteOptions& options) {
    auto packages = registry::collect_packages(options.index);
    auto checks = registry::load_checks(options.index);
    if (!packages || !checks) {
        return std::unexpected(!packages ? packages.error() : checks.error());
    }
    registry::Site site{.packages = std::move(*packages),
                        .checks = std::move(*checks),
                        .base_url = options.base_url,
                        .title = options.title,
                        .intro = options.intro,
                        .repository = options.repository};
    if (options.outside) {
        std::map<std::string, std::vector<std::string>> known;
        for (const auto& package : site.packages) {
            known[package.name] = registry::addresses_of(package);
        }
        auto outside = registry::load_outside(*options.outside, known);
        if (!outside) {
            return forward_error(outside);
        }
        for (const auto& note : outside->notes) {
            term::warn(note);
        }
        if (outside->skipped > 0) {
            term::warn(std::format("{} recipes of other package managers couldn't be read", outside->skipped));
        }
        if (outside->packages.empty() && outside->also.empty()) {
            term::warn(std::format("no `conan/recipes`, `vcpkg/ports` or `xmake/packages` with packages in `{}`",
                                   options.outside->string()));
        }
        site.outside = std::move(*outside);
    }
    if (options.advisories) {
        auto advisories = audit::load_database(*options.advisories);
        if (!advisories) {
            return forward_error(advisories);
        }
        for (const auto& advisory : *advisories) {
            const auto package = std::ranges::find(site.packages, advisory.package, &registry::SitePackage::name);
            if (advisory.withdrawn || package == site.packages.end()) {
                continue;
            }
            registry::SiteAdvisory shown{
                .package = advisory.package, .id = advisory.id, .title = advisory.title, .url = advisory.url};
            for (const auto& version : package->versions) {
                if (audit::affects(advisory, version.version)) {
                    shown.versions.push_back(version.version.to_string());
                }
            }
            site.advisories.push_back(std::move(shown));
        }
        std::ranges::sort(site.advisories, {}, &registry::SiteAdvisory::id);
    }
    if (options.readmes) {
        auto index =
            fs::absolute(options.index).and_then([](const path& dir) { return registry::Index::open(dir.string()); });
        if (!index) {
            return forward_error(index);
        }
        for (auto& package : site.packages) {
            const auto newest = registry::search_entry(package.name, package.versions);
            for (const auto& version : package.versions) {
                if (newest && version.version.to_string() == newest->version) {
                    if (const auto dir = index->fetch(package.name, version)) {
                        package.readme = registry::find_readme(*dir);
                    } else {
                        term::warn(std::format("no README for `{}`: {}", package.name, dir.error().message()));
                    }
                }
            }
        }
    }
    const auto files = registry::render_site(site);
    // Pages of packages that left the index would stay otherwise.
    const auto pages = options.out / "packages";
    if (const auto old = fs::list_files(pages, true)) {
        for (const auto& file : *old) {
            const auto relative = fs::relative(file, options.out);
            if (relative && file.filename() == "index.html" && !files.contains(relative->generic_string())) {
                (void)fs::remove_file(file);
            }
        }
    }
    for (const auto& [file, text] : files) {
        if (auto written = fs::write_if_changed(options.out / file, text); !written) {
            return forward_error(written);
        }
    }
    return site.packages.size();
}

} // namespace cx::index_tools

/**
 * @file index_tools.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief `cx index import`, `check`, `bump` and `site`.
 */
#include "cx/commands/index_tools.hpp"

#include "cx/buildsys/provision.hpp"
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
#include "cx/support/process.hpp"
#include "cx/support/term.hpp"
#include "cx/support/time.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <format>
#include <map>
#include <print>
#include <random>
#include <ranges>
#include <set>
#include <system_error>
#include <utility>

namespace cx::index_tools {
namespace {

using registry::IndexVersion;
using std::filesystem::path;

/// A README longer than this isn't one.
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

/// The versions in a package's file, none when the index doesn't have it.
Result<std::vector<IndexVersion>> versions_of(const path& index, const std::string& name) {
    const auto file = index / registry::index_path(name);
    if (!fs::exists(file)) {
        return std::vector<IndexVersion>{};
    }
    return fs::read_file(file).and_then(
        [&](const std::string& text) { return registry::parse_index_file(text, name, file.string()); });
}

path overlay_dir(const path& index, const std::string& name, const Version& version) {
    return index / "overlays" / package_file_name(name) / version.to_string();
}

/// Appends an entry (with `notes` above it) to a package's file and writes its overlay files.
Result<void> add_entry(const path& index, const std::string& name, const IndexVersion& entry,
                       const std::map<std::string, std::string>& overlay, const std::vector<std::string>& notes) {
    for (const auto& [file, text] : overlay) {
        if (auto written = fs::write_file(overlay_dir(index, name, entry.version) / file, text); !written) {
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

/// The registry URL a check uses for the index: another one than its users', so that the
/// check has a cache of its own, which it can empty.
Result<std::string> check_url(const path& index) {
    return fs::absolute(index).transform([](const path& dir) {
        auto text = dir.generic_string();
        while (text.size() > 1 && text.ends_with('/')) {
            text.pop_back();
        }
        return text + "/.";
    });
}

/// The program that uses the package.
Result<void> write_consumer(const path& dir, const CheckOptions& options, const IndexVersion& entry,
                            const std::optional<std::string>& header) {
    const bool c = entry.language == "c";
    const int standard = std::max(c ? 11 : 17, entry.public_standard().value_or(0));
    const auto manifest =
        std::format("[package]\nname = \"cx-index-check\"\nversion = \"0.0.0\"\nlanguage = \"{}\"\nstandard = {}\n\n"
                    "[dependencies]\n{} = {{ version = \"={}\", registry = \"index-check\" }}\n",
                    c ? "c" : "c++", standard, toml::format_key(options.name), options.version);
    const auto source =
        (header ? std::format("#include <{}>\n\n", *header) : std::string{}) + "int main(void) { return 0; }\n";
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
        auto text = fs::read_file(overlay_dir(index, name, entry.version) / file);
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
    auto versions = versions_of(options.index, options.name);
    if (!versions) {
        return forward_error(versions);
    }
    const auto entry = std::ranges::find(*versions, options.version, &IndexVersion::version);
    if (entry == versions->end()) {
        return fail("`{}` {} is not in the index `{}`", options.name, options.version, options.index.string());
    }
    const auto platform = options.target.value_or(std::string{provision::host_platform().value_or("unknown")});
    auto self = process::current_executable();
    auto temp = TempDir::create();
    auto url = check_url(options.index);
    if (!self || !temp || !url) {
        return std::unexpected(!self ? self.error() : !temp ? temp.error() : url.error());
    }
    // The archive and overlay are fetched and checked anew, and nothing stays in the cache.
    auto index = registry::Index::open(*url, "index-check");
    if (!index) {
        return forward_error(index);
    }
    if (auto emptied = fs::remove_all(index->cache_directory()); !emptied) {
        return forward_error(emptied);
    }
    term::status("Checking", "{} v{} on {}", options.name, options.version, platform);
    std::optional<std::string> header = options.header;
    auto sources = index->fetch(options.name, *entry);
    if (sources && !header) {
        header = main_header(headers_in(*sources / "include", true), options.name);
        if (!header) {
            header = main_header(headers_in(*sources, false), options.name);
        }
        if (!header) {
            term::note(
                std::format("cx can't tell which header of `{}` to include, so the check only links it; name one "
                            "with `--header`",
                            options.name));
        }
    }
    if (header && header->empty()) {
        header.reset();
    }
    const auto dir = temp->dir() / "check";
    if (auto written = write_consumer(dir, options, *entry, header); !written) {
        return forward_error(written);
    }
    bool ok = sources.has_value();
    if (!ok) {
        term::warn(sources.error().message());
    }
    for (const auto& profile : options.profiles) {
        if (!ok) {
            break;
        }
        std::vector<std::string> argv{self->string(), "build", "--profile", profile};
        if (options.target) {
            argv.insert(argv.end(), {"--target", *options.target});
        }
        auto built = process::run(argv, {.cwd = dir,
                                         .stdout_to_stderr = true,
                                         .env = {{"CX_REGISTRY_INDEX_CHECK", *url},
                                                 {"CX_ARTIFACT_CACHE", "false"},
                                                 {"CX_ARTIFACT_STORE", ""},
                                                 {"CX_VENDOR", ""}}});
        if (!built) {
            return forward_error(built);
        }
        ok = built->ok();
    }
    (void)fs::remove_all(index->cache_directory());
    if (options.record) {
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
        (void)fs::remove_all(overlay_dir(options.index, name, *version));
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

Result<std::size_t> site(const SiteOptions& options) {
    auto packages = registry::collect_packages(options.index);
    auto checks = registry::load_checks(options.index);
    if (!packages || !checks) {
        return std::unexpected(!packages ? packages.error() : checks.error());
    }
    registry::Site site{.packages = std::move(*packages),
                        .checks = std::move(*checks),
                        .base_url = options.base_url,
                        .title = options.title};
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

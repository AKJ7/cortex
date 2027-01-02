/**
 * @file index_tools.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief `cx index import`, `bump`, `revise`, `archives` and `site`, and the worker of a `cx-registry`; the other
 * index_*.cpp files have the rest.
 */
#include "cx/commands/index_tools.hpp"

#include "cx/commands/audit.hpp"
#include "cx/commands/index_files.hpp"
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
#include "cx/registry/source_scan.hpp"
#include "cx/support/fs.hpp"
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

/// The sources that upstream added to a directory whose files an overlay's CMakeLists.txt lists. Only what the
/// old release didn't have: the list may leave files out on purpose.
Result<std::vector<std::string>> new_sources(const IndexVersion& before, const std::string& archive,
                                             const IndexVersion& after, const std::string& cmake) {
    std::set<std::pair<path, std::string>> places;
    for (const auto& file : listed_sources(cmake)) {
        places.emplace(path{file}.parent_path(), path{file}.extension().string());
    }
    std::vector<std::string> out;
    if (places.empty()) {
        return out;
    }
    auto temp = TempDir::create();
    if (!temp) {
        return forward_error(temp);
    }
    auto unpacked = registry::unpack_archive(archive, temp->dir() / "new", after)
                        .and_then([&] { return download(*before.url); })
                        .and_then([&](const std::string& bytes) {
                            return registry::unpack_archive(bytes, temp->dir() / "old", before);
                        });
    if (!unpacked) {
        return forward_error(unpacked);
    }
    for (const auto& [dir, extension] : places) {
        const auto files = fs::list_files(temp->dir() / "new" / dir, false);
        if (!files) {
            continue; // the directory is gone, which the build says
        }
        for (const auto& file : *files) {
            if (file.extension() == extension && !fs::exists(temp->dir() / "old" / dir / file.filename())) {
                out.push_back((dir / file.filename()).generic_string());
            }
        }
    }
    return out;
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

namespace {

std::string quoted_list(const std::vector<std::string>& items) {
    std::string out;
    for (const auto& item : items) {
        out += (out.empty() ? "`" : ", `") + item + "`";
    }
    return out;
}

/// Completes a draft with what the sources say: a value where one clearly fits, else a note with the
/// candidates. Returns what was found, for people.
std::string complete_entry(IndexVersion& entry, const std::string& name, const path& sources,
                           std::vector<std::string>& notes) {
    std::string found;
    const auto add = [&](std::string text) { found += (found.empty() ? "" : ", ") + std::move(text); };
    const auto cmake = registry::scan_cmake(sources, name);
    if (entry.cx_package) {
        // Its cx.toml says all of it.
    } else if (!cmake.project) {
        notes.push_back(std::format("{}, so the entry needs an overlay with one: `cx index overlay {}` proposes how",
                                    kNoCMakeNote, name));
    } else {
        if (entry.targets.empty() && cmake.clear) {
            const auto& target = cmake.targets.front();
            entry.targets = {target.name};
            add(std::format("target `{}` ({}:{})", target.name, target.file, target.line));
        } else if (entry.targets.empty() && !cmake.targets.empty()) {
            constexpr std::size_t kMost = 8;
            std::vector<std::string> names;
            for (const auto& target : cmake.targets | std::views::take(kMost)) {
                names.push_back(target.name);
            }
            notes.push_back(std::format("several targets fit: {}; set `targets`", quoted_list(names)));
        } else if (entry.targets.empty()) {
            notes.push_back(std::format("{}; set `targets` if cx's guess doesn't link", kNoTargetNote));
        }
        constexpr std::string_view kPolicy = "CMAKE_POLICY_VERSION_MINIMUM";
        if (cmake.old_minimum && entry.options.try_emplace(std::string{kPolicy}, "3.5").second) {
            add(std::format("`{} = \"3.5\"`, because CMakeLists.txt:{} asks for CMake {}", kPolicy,
                            cmake.old_minimum->second, cmake.old_minimum->first));
        }
    }
    if (!entry.header) {
        const auto header = registry::find_header(sources, name);
        if (header.header) {
            add(std::format("header `{}`", *header.header));
        } else if (!header.candidates.empty()) {
            notes.push_back(std::format("cx can't tell which header programs include: {}; set `header`",
                                        quoted_list(header.candidates)));
        } else {
            notes.emplace_back("the sources have no header that programs could include; set `header`, to `\"\"` if there "
                               "is none");
        }
    }
    if (!entry.license) {
        if (const auto license = registry::find_license(sources)) {
            std::erase(notes, registry::kNoLicenseNote); // this one says more
            notes.push_back(std::format("`{}` is the text of `{}`; if nothing else applies to the library, set "
                                        "`license = \"{}\"`",
                                        license->first, license->second, license->second));
        }
    }
    return found;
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
    const auto found = complete_entry(entry, recipe.name, sources, notes);
    for (const auto& note : notes) {
        term::note(std::format("{} v{}: {}", recipe.name, entry.version, note));
    }
    if (dry_run) {
        std::print("{}", registry::serialize_index_version(entry));
        return Imported::Added;
    }
    return add_entry(index, recipe.name, entry, *overlay, notes).transform([&] {
        term::status("Added", "{} v{} to the index", recipe.name, entry.version);
        if (!found.empty()) {
            term::status("Found", "{}", found);
        }
        return Imported::Added;
    });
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
    const auto platform = check_platform(options.target);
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
                                       .isolated = options.isolated,
                                       .image = options.image,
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
        if (const auto cmake = overlay->find("CMakeLists.txt"); cmake != overlay->end()) {
            const auto added_files = new_sources(latest, *archive, entry, cmake->second);
            if (!added_files) {
                term::warn(std::format("cx couldn't compare the sources of `{}` with the last release's: {}", name,
                                       added_files.error().message()));
            } else if (!added_files->empty()) {
                term::warn(std::format("`{}` {} has new source files next to those that its overlay lists: {}; add "
                                       "them to `{}` if the library needs them, and run `cx index overlay {}`",
                                       name, *version, quoted_list(*added_files),
                                       (overlay_dir(options.index, name, entry) / "CMakeLists.txt").string(), name));
            }
        }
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

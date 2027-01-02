/**
 * @file index_overlay.cpp
 *
 * @copyright Copyright (C) 2027 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief `cx index overlay`: a CMakeLists.txt for upstream projects that have none cx could use.
 *
 * The result is an ordinary overlay file, to read and edit: sources are written out instead of a `file(GLOB)`,
 * so that a review sees them, and `cx index bump` can tell when a release adds one.
 */
#include "cx/commands/index_tools.hpp"

#include "cx/commands/index_files.hpp"
#include "cx/formats/sha256.hpp"
#include "cx/project/importer.hpp"
#include "cx/project/manifest.hpp"
#include "cx/registry/search.hpp"
#include "cx/registry/source_scan.hpp"
#include "cx/support/fs.hpp"
#include "cx/support/term.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <format>
#include <iterator>
#include <map>
#include <set>
#include <utility>

namespace cx::index_tools {
namespace {

using registry::IndexVersion;
using std::filesystem::path;

constexpr std::string_view kCMakeLists = "CMakeLists.txt";

bool is_c_source(const path& file) { return file.extension() == ".c"; }
bool is_source(const path& file) {
    static constexpr std::array kExtensions{".c", ".cc", ".cpp", ".cxx"};
    return std::ranges::contains(kExtensions, file.extension().string());
}

/// A relative directory or file of the sources, normalized, or an error: overlays never reach outside.
Result<std::string> inside(const path& sources, const std::string& text, std::string_view what) {
    const auto normal = path{text}.lexically_normal();
    auto out = normal.generic_string();
    while (out.size() > 1 && out.ends_with('/')) {
        out.pop_back();
    }
    if (normal.is_absolute() || out.starts_with("..") || !fs::is_directory(sources / normal)) {
        return fail("{} `{}` is not a directory of the sources", what, text);
    }
    return out;
}

/// An argument of a CMake command: quoted unless it is plain.
std::string cmake_word(const std::string& text) {
    const bool plain = std::ranges::all_of(text, [](unsigned char c) {
        return std::isalnum(c) != 0 || c == '/' || c == '.' || c == '_' || c == '-' || c == '+';
    });
    if (plain && !text.empty()) {
        return text;
    }
    std::string out = "\"";
    for (const char c : text) {
        out += (c == '"' || c == '\\' || c == '$' ? "\\" : "") + std::string{c};
    }
    return out + "\"";
}

/// Whether an entry is published: it is in the branch that the current one left.
Result<bool> is_published(const OverlayOptions& options, const IndexVersion& entry) {
    std::vector<std::string> branches{"origin/HEAD", "origin/main", "origin/master"};
    if (options.since) {
        branches = {*options.since};
    }
    for (const auto& branch : branches) {
        auto before = versions_at(options.index, branch);
        if (!before) {
            if (options.since) {
                return forward_error(before);
            }
            continue; // no such branch, or no git repository: nothing was published from here
        }
        const auto package = before->find(options.name);
        return package != before->end() && std::ranges::any_of(package->second, [&](const IndexVersion& v) {
                   return v.version == entry.version && v.revision == entry.revision;
               });
    }
    return false;
}

/// Writes an entry's overlay checksums and targets into its file.
Result<void> write_entry(const OverlayOptions& options, const IndexVersion& entry) {
    const auto file = options.index / registry::index_path(options.name);
    return fs::read_file(file)
        .and_then([&](const std::string& text) { return edit_overlay_fields(text, entry, options.name); })
        .and_then([&](const std::string& text) { return fs::write_file(file, text); })
        .and_then([&] { return registry::update_search_file(options.index, options.name); });
}

/// The checksums of the files that are in the overlay directory now.
Result<void> update_checksums(const OverlayOptions& options, IndexVersion entry, const path& dir) {
    auto files = fs::list_files(dir, true);
    if (!files) {
        return forward_error(files);
    }
    std::map<std::string, std::string> now;
    for (const auto& file : *files) {
        auto text = fs::read_file(file);
        if (!text) {
            return forward_error(text);
        }
        now.emplace(file.lexically_relative(dir).generic_string(), "sha256:" + sha256_hex(*text));
    }
    if (now == entry.overlay) {
        term::status("Unchanged", "the checksums of {} v{} are those of its overlay", options.name, entry.version);
        return {};
    }
    entry.overlay = std::move(now);
    return write_entry(options, entry).transform([&] {
        term::status("Updated", "the checksums of {} v{}", options.name, entry.version);
    });
}

/// The command that fits the sources, as far as they tell.
std::string propose(const path& sources, const std::string& name) {
    const auto command = std::format("cx index overlay {}", name);
    // Upstream's CMake project in a subdirectory: the nearest one with a library.
    std::vector<path> projects;
    std::set<std::string> directories; // with C or C++ sources
    if (const auto files = fs::list_files(sources, true)) {
        static constexpr std::array<std::string_view, 9> kSide{"test",      "tests", "example", "examples", "bench",
                                                               "benchmark", "doc",   "docs",    "fuzz"};
        for (const auto& file : *files) {
            const auto relative = file.lexically_relative(sources);
            if (std::ranges::any_of(relative.parent_path(),
                                    [](const path& part) { return std::ranges::contains(kSide, part.string()); })) {
                continue;
            }
            if (file.filename() == kCMakeLists && relative.has_parent_path()) {
                projects.push_back(relative.parent_path());
            } else if (is_source(file)) {
                const auto dir = relative.parent_path().generic_string();
                directories.insert((dir.empty() ? "" : dir + "/") + "*" + file.extension().string());
            }
        }
    }
    std::ranges::sort(projects, {}, [](const path& p) { return std::pair{std::ranges::distance(p), p}; });
    for (const auto& project : projects) {
        if (!registry::scan_cmake(sources / project, name).targets.empty()) {
            return std::format("{} --subdirectory {}", command, project.generic_string());
        }
    }
    const auto include = fs::is_directory(sources / "include") ? " --include include" : "";
    if (directories.empty()) {
        return std::format("{} --header-only{}", command, include);
    }
    constexpr std::size_t kMost = 4;
    std::string out = command;
    for (std::size_t n = 0; const auto& glob : directories) {
        if (++n > kMost) {
            break;
        }
        out += std::format(" --sources '{}'", glob);
    }
    return out + include;
}

/// The files that the globs name, sorted.
Result<std::vector<std::string>> expand(const path& sources, const std::vector<std::string>& globs) {
    auto files = fs::list_files(sources, true);
    if (!files) {
        return forward_error(files);
    }
    std::set<std::string> out;
    for (const auto& glob : globs) {
        bool any = false;
        for (const auto& file : *files) {
            const auto name = file.lexically_relative(sources).generic_string();
            if (is_source(file) && fs::glob_match(glob, name)) {
                out.insert(name);
                any = true;
            }
        }
        if (!any) {
            return fail("`--sources {}` matches no C or C++ source file of the archive", glob);
        }
    }
    return std::vector<std::string>(out.begin(), out.end());
}

} // namespace

std::string overlay_text(const OverlayPlan& plan) {
    const auto& name = plan.target;
    std::string out;
    std::string_view why;
    switch (plan.shape) {
    case OverlayShape::HeaderOnly:
        why = "Upstream has no CMake project cx can use; this library is headers only.";
        break;
    case OverlayShape::Sources:
        why = "Upstream has no CMake project cx can use, so the sources are listed here.";
        break;
    case OverlayShape::Subdirectory: why = "Upstream's CMake project isn't at the top of the archive."; break;
    }
    const auto* languages = plan.c ? (plan.cxx ? "C CXX" : "C") : "CXX";
    // Another name than upstream's own project(), which the subdirectory has.
    out += std::format("# {}\ncmake_minimum_required(VERSION 3.16)\nproject({} LANGUAGES {})\n", why,
                       plan.shape == OverlayShape::Subdirectory ? name + "-top" : name, languages);
    if (plan.shape == OverlayShape::Subdirectory) {
        return out + std::format("add_subdirectory({})\n", cmake_word(plan.subdirectory));
    }
    if (plan.threads) {
        out += "find_package(Threads REQUIRED)\n";
    }
    const bool interface = plan.shape == OverlayShape::HeaderOnly;
    if (interface) {
        out += std::format("add_library({} INTERFACE)\n", name);
    } else {
        out += std::format("add_library({} STATIC", name);
        for (const auto& source : plan.sources) {
            out += "\n    " + cmake_word(source);
        }
        out += ")\n";
    }
    out += std::format("add_library({0}::{0} ALIAS {0})\ntarget_include_directories({0} {1}", name,
                       interface ? "INTERFACE" : "PUBLIC");
    for (const auto& dir : plan.includes) {
        // Absolute: cx adds the project with add_subdirectory().
        out += std::format(" \"${{CMAKE_CURRENT_SOURCE_DIR}}{}{}\"", dir == "." ? "" : "/", dir == "." ? "" : dir);
    }
    out += ")\n";
    if (plan.threads) {
        out += std::format("target_link_libraries({} {} Threads::Threads)\n", name, interface ? "INTERFACE" : "PUBLIC");
    }
    if (plan.math) {
        out += std::format("if(UNIX)\n    target_link_libraries({} {} m)\nendif()\n", name,
                           interface ? "INTERFACE" : "PUBLIC");
    }
    return out;
}

std::vector<std::string> listed_sources(std::string_view text) {
    std::set<std::string> out;
    if (const auto commands = importer::tokenize_cmake(text)) {
        constexpr std::string_view kHere = "${CMAKE_CURRENT_SOURCE_DIR}/";
        for (const auto& command : *commands) {
            if (command.name != "add_library" && command.name != "target_sources" && command.name != "set" &&
                command.name != "list") {
                continue;
            }
            for (const auto& argument : command.arguments) {
                auto file = argument.text.starts_with(kHere) ? argument.text.substr(kHere.size()) : argument.text;
                if (is_source(file) && !file.contains('$') && !file.contains('*')) {
                    out.insert(path{file}.lexically_normal().generic_string());
                }
            }
        }
    }
    return {out.begin(), out.end()};
}

Result<void> overlay(const OverlayOptions& options) {
    const auto& name = options.name;
    const int shapes =
        (options.header_only ? 1 : 0) + (options.sources.empty() ? 0 : 1) + (options.subdirectory ? 1 : 0);
    if (shapes > 1) {
        return fail_kind(ErrorKind::Usage, "`--header-only`, `--sources` and `--subdirectory` are different shapes; "
                                           "use one of them");
    }
    if (shapes == 0 && (!options.includes.empty() || options.threads || options.math)) {
        return fail_kind(ErrorKind::Usage, "`--include`, `--threads` and `--math` go with `--header-only` or "
                                           "`--sources`");
    }
    if (options.subdirectory && (!options.includes.empty() || options.threads || options.math)) {
        return fail_kind(ErrorKind::Usage, "with `--subdirectory`, upstream's CMake project says what it links and "
                                           "where its headers are");
    }
    auto versions = versions_of(options.index, name);
    if (!versions) {
        return forward_error(versions);
    }
    const auto chosen =
        options.version
            ? std::ranges::find_if(*versions,
                                   [&](const IndexVersion& v) { return v.version.to_string() == *options.version; })
        : versions->empty() ? versions->end()
                            : std::prev(versions->end());
    if (chosen == versions->end()) {
        return fail("`{}`{} is not in the index `{}`; draft its entry first, with `cx index import` or by hand", name,
                    options.version ? " " + *options.version : "", options.index.string());
    }
    auto entry = *chosen;
    auto published = is_published(options, entry);
    if (!published) {
        return forward_error(published);
    }
    if (*published) {
        return fail("`{0}` {1} is published already and can't change; make a revision of it first: `cx index revise "
                    "{0}@{1}`",
                    name, entry.version);
    }
    const auto dir = overlay_dir(options.index, name, entry);
    if (shapes == 0 && fs::is_directory(dir)) {
        return update_checksums(options, std::move(entry), dir);
    }
    auto temp = TempDir::create();
    auto index = fs::absolute(options.index).and_then([&](const path& root) -> Result<registry::Index> {
        if (!temp) {
            return forward_error(temp);
        }
        return registry::Index::open(root.generic_string(), std::nullopt, {}, {}, std::nullopt,
                                     temp->dir() / "registry");
    });
    if (!index) {
        return forward_error(index);
    }
    // Upstream's sources, without the overlay that is about to change.
    auto bare = entry;
    bare.overlay.clear();
    bare.cx_package = false;
    auto sources = index->fetch(name, bare);
    if (!sources) {
        return forward_error(sources);
    }
    if (shapes == 0) {
        term::status("Proposed", "`{}`", propose(*sources, name));
        return {};
    }
    if (entry.cx_package) {
        return fail("`{}` {} is a cx package (`build = \"cx\"`), so a CMakeLists.txt wouldn't be used; "
                    "if its sources have no cx.toml, set `build = \"cmake\"` in the entry",
                    name, entry.version);
    }
    OverlayPlan plan{.target = std::string{package_base_name(name)}, .threads = options.threads, .math = options.math};
    for (const auto& include : options.includes) {
        auto checked = inside(*sources, include, "`--include`");
        if (!checked) {
            return forward_error(checked);
        }
        plan.includes.push_back(std::move(*checked));
    }
    if (plan.includes.empty()) {
        plan.includes.emplace_back(fs::is_directory(*sources / "include") ? "include" : ".");
    }
    entry.targets = {std::format("{0}::{0}", plan.target)};
    std::vector<std::string> candidates;
    if (options.subdirectory) {
        auto checked = inside(*sources, *options.subdirectory, "`--subdirectory`");
        if (!checked) {
            return forward_error(checked);
        }
        if (!fs::is_regular_file(*sources / *checked / kCMakeLists)) {
            return fail("`{}` has no CMakeLists.txt in the sources", *checked);
        }
        plan.shape = OverlayShape::Subdirectory;
        plan.subdirectory = std::move(*checked);
        plan.c = true;
        const auto facts = registry::scan_cmake(*sources / plan.subdirectory, name);
        for (const auto& target : facts.targets) {
            candidates.push_back(target.name);
        }
        entry.targets = facts.clear ? std::vector{candidates.front()} : chosen->targets;
    } else if (!options.sources.empty()) {
        auto files = expand(*sources, options.sources);
        if (!files) {
            return forward_error(files);
        }
        plan.shape = OverlayShape::Sources;
        plan.sources = std::move(*files);
        plan.c = std::ranges::any_of(plan.sources, [](const std::string& file) { return is_c_source(file); });
        plan.cxx = !std::ranges::all_of(plan.sources, [](const std::string& file) { return is_c_source(file); });
    } else {
        plan.c = entry.language == "c";
        plan.cxx = !plan.c;
    }
    const auto text = overlay_text(plan);
    entry.overlay[std::string{kCMakeLists}] = "sha256:" + sha256_hex(text);
    const auto file = dir / kCMakeLists;
    if (fs::exists(file)) {
        return fail("`{}` exists; cx doesn't replace it: edit it and run `cx index overlay {}` for its checksum, or "
                    "remove it first",
                    file.string(), name);
    }
    return fs::write_file(file, text).and_then([&]() -> Result<void> {
        if (auto written = write_entry(options, entry); !written) {
            (void)fs::remove_file(file);
            return written;
        }
        const auto shown = file.lexically_relative(options.index).generic_string();
        if (entry.targets.empty()) {
            std::string list;
            for (const auto& candidate : candidates) {
                list += (list.empty() ? "`" : ", `") + candidate + "`";
            }
            term::status("Wrote", "{}", shown);
            term::note(list.empty() ? "cx can't tell which target it makes; set `targets` in the entry"
                                    : std::format("several targets fit: {}; set `targets` in the entry", list));
            return {};
        }
        term::status("Wrote", "{}, target `{}`", shown, entry.targets.front());
        return {};
    });
}

} // namespace cx::index_tools

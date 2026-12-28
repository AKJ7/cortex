/**
 * @file install.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Runs the install step, keeps `.cx-installed.toml`, and removes installed files.
 */
#include "cx/buildsys/install.hpp"

#include "cx/buildsys/ninja_gen.hpp"

#include "cx/buildsys/provision.hpp"
#include "cx/formats/toml.hpp"
#include "cx/support/fs.hpp"
#include "cx/support/process.hpp"

#include <algorithm>
#include <cstdlib>
#include <ranges>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cx::install {
namespace {

using std::filesystem::path;

std::optional<std::string> env(const char* name) {
    const char* value = std::getenv(name);
    return value != nullptr && *value != '\0' ? std::optional<std::string>{value} : std::nullopt;
}

std::string list(const std::vector<std::string>& items) {
    std::string out = "[";
    for (std::size_t i = 0; i < items.size(); ++i) {
        out += (i == 0 ? "\n    " : ",\n    ") + toml::quote(items[i]);
    }
    return out + (items.empty() ? "]" : ",\n]");
}

} // namespace

Result<path> default_root() {
    if (auto root = env("CX_INSTALL_ROOT")) {
        return path{*root};
    }
#ifdef _WIN32
    if (auto local = env("LOCALAPPDATA")) {
        return path{*local} / "cx" / "install";
    }
#endif
    if (auto home = env("HOME")) {
        return path{*home} / ".local";
    }
    return fail("cannot determine where to install; pass `--root <DIR>` or set CX_INSTALL_ROOT");
}

Result<std::vector<Record>> read_records(const path& root) {
    const auto file = root / kRecordFile;
    if (!fs::exists(file)) {
        return std::vector<Record>{};
    }
    return toml::parse_file(file).and_then([&](const toml::Table& doc) -> Result<std::vector<Record>> {
        std::vector<Record> out;
        const auto* packages = toml::find(doc, "package");
        if (packages == nullptr) {
            return out;
        }
        if (!packages->is_array()) {
            return fail("`{}` is not a cx install record", file.string());
        }
        for (const auto& entry : packages->as_array()) {
            const auto text = [&](std::string_view key) {
                const auto* v = entry.find(key);
                return v != nullptr && v->is_string() ? v->as_string() : std::string{};
            };
            Record r{.name = text("name"), .version = text("version"), .source = text("source"), .files = {}};
            if (const auto* files = entry.find("files"); files != nullptr && files->is_array()) {
                for (const auto& f : files->as_array()) {
                    if (f.is_string()) {
                        r.files.push_back(f.as_string());
                    }
                }
            }
            if (!r.name.empty()) {
                out.push_back(std::move(r));
            }
        }
        return out;
    });
}

Result<void> write_records(const path& root, std::vector<Record> records) {
    std::ranges::sort(records, {}, &Record::name);
    std::string text = "# Written by `cx install`: the files it installed here, for `cx uninstall`.\n";
    for (const auto& r : records) {
        text += std::format("\n[[package]]\nname = {}\nversion = {}\nsource = {}\nfiles = {}\n", toml::quote(r.name),
                            toml::quote(r.version), toml::quote(r.source), list(r.files));
    }
    return fs::write_file(root / kRecordFile, text);
}

namespace {

/// The Ninja backend's install list (ninja_gen.hpp): `<component>\t<file>\t<destination>` lines.
/// Copies each file of the components into `<root>/<destination>/`, keeping its permissions.
Result<std::vector<std::string>> copy_listed(const path& list, const path& root,
                                             const std::vector<std::string>& components) {
    auto text = fs::read_file(list);
    if (!text) {
        return forward_error(text);
    }
    std::set<std::string> files;
    for (auto part : *text | std::views::split('\n')) {
        const std::string_view line{part.begin(), part.end()};
        const auto tab = line.find('\t');
        const auto second = line.find('\t', tab + 1);
        if (tab == std::string_view::npos || second == std::string_view::npos ||
            !std::ranges::contains(components, line.substr(0, tab))) {
            continue;
        }
        const path from{std::string{line.substr(tab + 1, second - tab - 1)}};
        const auto dir = root / std::string{line.substr(second + 1)};
        if (auto made = fs::create_directories(dir); !made) {
            return forward_error(made);
        }
        std::error_code ec;
        std::filesystem::copy_file(from, dir / from.filename(), std::filesystem::copy_options::overwrite_existing, ec);
        if (ec) {
            return fail("could not install `{}` into `{}`: {}", from.string(), dir.string(), ec.message());
        }
        files.insert((dir / from.filename()).lexically_relative(root).generic_string());
    }
    return std::vector<std::string>{files.begin(), files.end()};
}

} // namespace

std::vector<std::string> manifest_files(std::string_view text, const path& root) {
    std::set<std::string> files;
    for (auto part : text | std::views::split('\n')) {
        std::string line{part.begin(), part.end()};
        if (line.ends_with('\r')) {
            line.pop_back(); // CMake writes the manifest in text mode: CRLF on Windows
        }
        if (line.empty()) {
            continue;
        }
        auto relative = path{line}.lexically_relative(root).generic_string();
        files.insert(relative.empty() || relative.starts_with("..") ? line : relative);
    }
    return std::vector<std::string>{files.begin(), files.end()};
}

Result<std::vector<std::string>> run(const path& build_dir, const path& root,
                                     const std::vector<std::string>& components, std::string_view config, bool strip) {
    if (const auto list = build_dir / ninja_gen::kInstallList; fs::exists(list)) {
        return copy_listed(list, root, components);
    }
    std::set<std::string> files;
    for (const auto& component : components) {
        const auto manifest = build_dir / std::format("install_manifest_{}.txt", component);
        (void)fs::remove_file(manifest);
        // The CMake cx builds with: from PATH, or the one cx manages (see provision.hpp).
        auto cmake = provision::require(provision::Tool::CMake);
        if (!cmake) {
            return forward_error(cmake);
        }
        std::vector<std::string> argv{cmake->program.string(), "--install",   build_dir.string(), "--prefix",
                                      root.string(),           "--component", component,          "--config",
                                      std::string{config}};
        if (strip) {
            argv.emplace_back("--strip");
        }
        auto ran = process::run_checked(argv, {.capture_stdout = true});
        if (!ran) {
            return forward_error(ran);
        }
        if (!fs::exists(manifest)) {
            continue; // nothing in this component
        }
        auto text = fs::read_file(manifest);
        if (!text) {
            return forward_error(text);
        }
        for (auto& file : manifest_files(*text, root)) {
            files.insert(std::move(file));
        }
    }
    return std::vector<std::string>{files.begin(), files.end()};
}

Result<std::size_t> remove_files(const path& root, const std::vector<std::string>& files) {
    std::size_t removed = 0;
    std::set<path> dirs;
    for (const auto& f : files) {
        const auto file = root / f;
        if (fs::exists(file)) {
            if (auto r = fs::remove_file(file); !r) {
                return forward_error(r);
            }
            ++removed;
        }
        for (auto dir = file.parent_path(); dir != root && dir.has_parent_path() && dir.parent_path() != dir;
             dir = dir.parent_path()) {
            dirs.insert(dir);
        }
    }
    // Deepest first, and only directories that are now empty.
    std::vector<path> ordered{dirs.begin(), dirs.end()};
    std::ranges::sort(ordered, [](const path& a, const path& b) { return a.string().size() > b.string().size(); });
    for (const auto& dir : ordered) {
        std::error_code ec;
        if (std::filesystem::is_empty(dir, ec) && !ec) {
            std::filesystem::remove(dir, ec);
        }
    }
    return removed;
}

} // namespace cx::install

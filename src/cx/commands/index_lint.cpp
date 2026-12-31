/**
 * @file index_lint.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief `cx index lint`: what a machine can tell about index entries without building them.
 */
#include "cx/commands/index_tools.hpp"

#include "cx/formats/sha256.hpp"
#include "cx/formats/spdx.hpp"
#include "cx/project/manifest.hpp"
#include "cx/registry/site.hpp"
#include "cx/support/fs.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <format>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cx::index_tools {
namespace {

using registry::IndexVersion;
using std::filesystem::path;

/// A name without what people spell differently: `nlohmann_json` is `nlohmann-json`.
std::string plain_name(std::string_view name) {
    std::string out;
    for (const char c : name) {
        if (c != '-' && c != '_') {
            out += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
    }
    return out;
}

/// An entry without what may change after it was published: what people read, and whether it is yanked.
std::string fixed_part(IndexVersion entry) {
    entry.yanked = false;
    entry.platforms.clear();
    entry.description.reset();
    entry.license.reset();
    entry.header.reset();
    entry.homepage.reset();
    return registry::serialize_index_version(entry);
}

class Linter {
public:
    Linter(const path& index, std::set<std::string> names) : index_(index), names_(std::move(names)) {}

    void add(std::string_view rule, std::string message) {
        problems_.push_back({.rule = std::string{rule}, .message = std::move(message)});
    }

    /// The fields and files of one version.
    void version(const std::string& name, const IndexVersion& v) {
        const auto label = std::format("`{}` {}", name, v.version);
        if (!v.description || v.description->empty()) {
            add("no-description", std::format("{} has no `description`; add upstream's summary in a sentence", label));
        }
        if (!v.license) {
            add("no-license", std::format("{} has no `license`; add its SPDX expression, such as `MIT`", label));
        } else if (const auto parsed = spdx::parse(*v.license); !parsed) {
            add("bad-license", std::format("{}: `license`: {}", label, parsed.error().message()));
        }
        if (!v.cx_package && v.targets.empty()) {
            add("no-targets", std::format("{} has no `targets`; name the CMake targets to link", label));
        }
        if (!v.published) {
            add("no-published",
                std::format("{} has no `published`; add when it enters the index, in UTC: "
                            "`published = \"2026-01-31T12:00:00Z\"`",
                            label));
        }
        if (!v.checksum.starts_with("sha256:") || v.checksum.size() != 7 + 64) {
            add("bad-checksum", std::format("{} needs the archive's `checksum = \"sha256:<64 hex digits>\"`", label));
        }
        static constexpr std::array<std::string_view, 5> kMoving{"/refs/heads/", "/archive/main.", "/archive/master.",
                                                                 "/archive/develop.", "/archive/HEAD."};
        if (v.url && std::ranges::any_of(kMoving, [&](std::string_view part) { return v.url->contains(part); })) {
            add("moving-archive", std::format("{} points at a branch, whose archive changes; use a release or a tag",
                                              label));
        }
        for (const auto& dep : v.dependencies) {
            if (!names_.contains(dep.name)) {
                add("unknown-dependency",
                    std::format("{} depends on `{}`, which the index doesn't have; add it first", label, dep.name));
            }
        }
        const auto dir = index_ / "overlays" / package_file_name(name) / v.version.to_string();
        for (const auto& [file, checksum] : v.overlay) {
            const auto text = fs::read_file(dir / file);
            if (!text) {
                add("missing-overlay", std::format("{}: `{}` is missing", label, (dir / file).generic_string()));
            } else if ("sha256:" + sha256_hex(*text) != checksum) {
                add("changed-overlay", std::format("{}: `{}` isn't what `[version.overlay]` has the checksum of", label,
                                                   (dir / file).generic_string()));
            }
        }
    }

    /// The package's file: what isn't part of any version's fields.
    Result<void> file(const std::string& name) {
        return fs::read_file(index_ / registry::index_path(name)).transform([&](const std::string& text) {
            std::size_t todos = 0;
            for (auto at = text.find("# TODO:"); at != std::string::npos; at = text.find("# TODO:", at + 1)) {
                ++todos;
            }
            if (todos > 0) {
                add("todo", std::format("`{}` has {} `# TODO:` line{}; solve each, or say in a comment why it "
                                        "doesn't matter",
                                        name, todos, todos == 1 ? "" : "s"));
            }
        });
    }

    /// Published versions are in people's lockfiles, so they stay as they are.
    void history(const std::string& name, const std::vector<IndexVersion>& before,
                 const std::vector<IndexVersion>& now) {
        for (const auto& old : before) {
            const auto v = std::ranges::find(now, old.version, &IndexVersion::version);
            if (v == now.end()) {
                add("removed-version",
                    std::format("`{}` {} is gone, but projects may have it in their `cx.lock`; keep it, with "
                                "`yanked = true`",
                                name, old.version));
            } else if (fixed_part(old) != fixed_part(*v)) {
                add("changed-version",
                    std::format("`{}` {} is published already and can't change; yank it, and add the fix with the next "
                                "version",
                                name, old.version));
            }
        }
    }

    std::vector<Problem> take() { return std::move(problems_); }

private:
    const path& index_;
    std::set<std::string> names_;
    std::vector<Problem> problems_;
};

} // namespace

Result<std::vector<Problem>> lint(const path& index, const std::optional<std::string>& since) {
    auto packages = registry::collect_packages(index);
    if (!packages) {
        return forward_error(packages);
    }
    auto before = since ? versions_at(index, *since)
                        : Result<std::map<std::string, std::vector<IndexVersion>>>{
                              std::map<std::string, std::vector<IndexVersion>>{}};
    if (!before) {
        return forward_error(before);
    }
    std::set<std::string> names;
    std::map<std::string, std::string> plain;
    for (const auto& package : *packages) {
        names.insert(package.name);
    }
    Linter linter{index, std::move(names)};
    for (const auto& package : *packages) {
        const auto& old = (*before)[package.name];
        const auto [same, added] = plain.emplace(plain_name(package.name), package.name);
        if (!added && (!since || old.empty() || (*before)[same->second].empty())) {
            linter.add("similar-name", std::format("`{}` and `{}` differ only in how they are spelled; keep one",
                                                   same->second, package.name));
        }
        bool changed = !since;
        for (const auto& version : package.versions) {
            const auto was = std::ranges::find(old, version.version, &IndexVersion::version);
            const bool same_entry = was != old.end() && registry::serialize_index_version(*was) ==
                                                            registry::serialize_index_version(version);
            changed = changed || !same_entry;
            if (!version.yanked && !same_entry) {
                linter.version(package.name, version);
            }
        }
        if (changed) {
            if (auto read = linter.file(package.name); !read) {
                return forward_error(read);
            }
        }
        linter.history(package.name, old, package.versions);
    }
    for (const auto& [name, versions] : *before) {
        if (!versions.empty() && std::ranges::find(*packages, name, &registry::SitePackage::name) == packages->end()) {
            linter.history(name, versions, {});
        }
    }
    return linter.take();
}

} // namespace cx::index_tools

/**
 * @file workspace.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Finding the project around the current directory, and loading workspaces and their members.
 */
#include "cx/project/workspace.hpp"

#include "cx/support/fs.hpp"
#include "cx/support/term.hpp"

#include <algorithm>
#include <cstddef>
#include <format>
#include <set>

namespace cx {
namespace {

using std::filesystem::path;

bool has_wildcard(std::string_view pattern) { return pattern.find_first_of("*?") != std::string_view::npos; }

std::string normalized(std::string_view pattern) {
    auto p = path{std::string{pattern}}.lexically_normal().generic_string();
    while (p.ends_with('/')) {
        p.pop_back();
    }
    return p;
}

/// Directories below `root` (relative, `/`-separated) that contain a cx.toml,
/// skipping directories that never hold members.
Result<std::vector<std::string>> package_dirs(const path& root) {
    std::vector<std::string> out;
    std::error_code ec;
    std::filesystem::recursive_directory_iterator it{root, ec};
    for (; !ec && it != std::filesystem::recursive_directory_iterator{}; it.increment(ec)) {
        if (!it->is_directory(ec)) {
            continue;
        }
        const auto name = it->path().filename().string();
        if (name == "target" || name.starts_with('.')) {
            it.disable_recursion_pending();
            continue;
        }
        if (fs::is_regular_file(it->path() / kManifestName)) {
            out.push_back(it->path().lexically_relative(root).generic_string());
        }
    }
    if (ec) {
        return fail("could not list the directories of `{}`: {}", root.string(), ec.message());
    }
    return out;
}

bool excluded(const WorkspaceSpec& spec, const std::string& relative) {
    return std::ranges::any_of(spec.exclude,
                               [&](const std::string& p) { return fs::glob_match(normalized(p), relative); });
}

/// All features of a package, including its optional dependencies.
std::vector<std::string> all_features(const Manifest& m) {
    std::vector<std::string> out;
    for (const auto& [feature, _] : m.features) {
        out.push_back(feature);
    }
    for (const auto& dep : m.dependencies) {
        if (dep.optional) {
            out.push_back(dep.name);
        }
    }
    return out;
}

} // namespace

const Manifest* Workspace::find(std::string_view name) const {
    auto it = std::ranges::find(members, name, &Manifest::name);
    return it == members.end() ? nullptr : &*it;
}

Result<std::vector<path>> member_directories(const path& root, const WorkspaceSpec& spec) {
    std::set<std::string> found;
    std::optional<std::vector<std::string>> candidates; // listed lazily, only for globs
    for (const auto& raw : spec.members) {
        const auto pattern = normalized(raw);
        if (!has_wildcard(pattern)) {
            if (!fs::is_regular_file(root / pattern / kManifestName)) {
                return fail("workspace member `{}` has no cx.toml (looked for `{}`)", raw,
                            (root / pattern / kManifestName).string());
            }
            if (!excluded(spec, pattern)) {
                found.insert(pattern);
            }
            continue;
        }
        if (!candidates) {
            auto dirs = package_dirs(root);
            if (!dirs) {
                return forward_error(dirs);
            }
            candidates = std::move(*dirs);
        }
        for (const auto& dir : *candidates) {
            if (fs::glob_match(pattern, dir) && !excluded(spec, dir)) {
                found.insert(dir);
            }
        }
    }
    std::vector<path> out;
    for (const auto& dir : found) {
        out.push_back((root / dir).lexically_normal());
    }
    return out;
}

Result<Workspace> load_workspace(const path& root) {
    return load_manifest(root)
        .and_then([](Manifest manifest) -> Result<Workspace> {
            if (!manifest.workspace) {
                return fail("`{}` has no [workspace] section", manifest.manifest_path().string());
            }
            Workspace ws;
            ws.root = manifest.root;
            auto dirs = member_directories(ws.root, *manifest.workspace);
            if (!dirs) {
                return forward_error(dirs);
            }
            if (!manifest.is_virtual) {
                ws.members.push_back(manifest); // the root package is always a member
            }
            for (const auto& dir : *dirs) {
                if (dir == ws.root) {
                    continue;
                }
                auto member = load_manifest(dir);
                if (!member) {
                    return forward_error(member);
                }
                if (member->workspace) {
                    return fail("workspace member `{}` has its own [workspace]; workspaces can't be nested",
                                member->manifest_path().string());
                }
                if (!member->patches.empty()) {
                    term::warn(
                        std::format("`[patch]` in `{}` is ignored: only the workspace root's `[patch]` counts; move "
                                    "it to `{}`",
                                    member->manifest_path().string(), (ws.root / kManifestName).string()));
                }
                ws.members.push_back(std::move(*member));
            }
            std::ranges::sort(ws.members, {}, &Manifest::name);
            for (std::size_t i = 0; i < ws.members.size(); ++i) {
                if (ws.members[i].name == kWorkspaceRootName) {
                    return fail("workspace member `{}` can't be called `{}`: the name is reserved for the workspace "
                                "itself",
                                ws.members[i].root.string(), kWorkspaceRootName);
                }
                if (i > 0 && ws.members[i].name == ws.members[i - 1].name) {
                    return fail("two workspace members are called `{}`: `{}` and `{}`", ws.members[i].name,
                                ws.members[i - 1].root.string(), ws.members[i].root.string());
                }
            }
            if (ws.members.empty()) {
                return fail("the workspace at `{}` has no members: list their directories in `workspace.members`",
                            ws.root.string());
            }
            ws.manifest = std::move(manifest);
            return ws;
        })
        .transform_error(with_kind(ErrorKind::Manifest));
}

Result<Project> find_project(const path& start) {
    // Spelled as load_manifest() spells the roots it is compared with: on Windows, one directory has several names
    // (`c:\ws` and `C:\ws`, or a short name such as `RUNNER~1`), and VS Code starts programs in `c:\`.
    auto resolved = fs::weakly_canonical(start);
    if (!resolved) {
        return forward_error(resolved);
    }
    const auto& cwd = *resolved;
    const auto package_root = find_project_root(cwd);
    if (!package_root) {
        return fail_kind(ErrorKind::Manifest, "could not find `{}` in `{}` or any parent directory", kManifestName,
                         cwd.string());
    }
    const auto workspace_root = find_workspace_root(*package_root);
    if (!workspace_root) {
        return load_manifest(*package_root).transform([](Manifest m) { return Project{.package = std::move(m)}; });
    }
    return load_workspace(*workspace_root).and_then([&](Workspace ws) -> Result<Project> {
        Project project;
        if (*package_root == ws.root) {
            project.at_workspace_root = true;
            if (!ws.manifest.is_virtual) {
                project.package = ws.manifest;
            }
            project.workspace = std::move(ws);
            return project;
        }
        auto member = std::ranges::find(ws.members, *package_root, &Manifest::root);
        if (member != ws.members.end()) {
            project.package = *member;
            project.workspace = std::move(ws);
            return project;
        }
        const auto relative = package_root->lexically_relative(ws.root).generic_string();
        if (excluded(*ws.manifest.workspace, relative)) {
            // Excluded packages are standalone, with their own cx.lock and target/.
            return load_manifest(*package_root).transform([](Manifest m) { return Project{.package = std::move(m)}; });
        }
        return fail_kind(ErrorKind::Manifest,
                         "the package at `{0}` is inside the workspace at `{1}`, but `workspace.members` doesn't list "
                         "it; add \"{2}\" to `members` in `{3}`, or to `exclude` to build it on its own",
                         package_root->string(), ws.root.string(), relative, ws.manifest.manifest_path().string());
    });
}

Manifest workspace_root_manifest(const Workspace& ws, const MemberSelection& selection) {
    Manifest root;
    root.root = ws.root;
    root.name = std::string{kWorkspaceRootName};
    root.version = "0.0.0";
    root.profiles = ws.manifest.profiles;
    root.test = ws.manifest.test;
    root.resolver = ws.manifest.resolver;
    root.patches = ws.manifest.patches; // like the profiles, only the root's
    root.policy = ws.manifest.policy;   // the dependency policy: the same
    // Only the root's toolchain counts, as with its profiles; so do its GPU architectures and compiler.
    root.toolchain = ws.manifest.toolchain;
    root.build.cuda = ws.manifest.build.cuda;
    root.build.hip = ws.manifest.build.hip;
    root.build.sycl = ws.manifest.build.sycl;
    root.platforms = ws.manifest.platforms;
    root.target_builds = ws.manifest.target_builds; // firmware settings, for every member's programs
    // The standard dependencies are measured against: the newest any C++
    // member uses (or, in a C-only workspace, the newest C standard).
    const bool any_cxx = std::ranges::any_of(ws.members, [](const Manifest& m) { return m.language == Language::Cxx; });
    root.language = any_cxx || ws.members.empty() ? Language::Cxx : Language::C;
    root.standard = 0;
    for (const auto& member : ws.members) {
        if (member.language == root.language &&
            (root.standard == 0 || standard_year(root.language, member.standard) >
                                       standard_year(root.language, root.standard))) {
            root.standard = member.standard;
        }
    }
    if (root.standard == 0) {
        root.standard = 23;
    }
    for (const auto& member : ws.members) {
        root.workspace_members.push_back(member.name);
        Dependency dep;
        dep.name = member.name;
        dep.kind = Dependency::Kind::Path;
        dep.path.path = member.root;
        const bool selected = !selection.member || *selection.member == member.name;
        if (selected) {
            dep.features = selection.features.features;
            dep.default_features = !selection.features.no_default_features;
            if (selection.features.all_features) {
                dep.features = all_features(member);
            }
        }
        root.dependencies.push_back(std::move(dep));
    }
    // Members' dev-dependencies are solved with the workspace, so their tests build.
    for (const auto& member : ws.members) {
        for (const auto& dev : member.dev_dependencies) {
            if (ws.find(dev.name) == nullptr &&
                !std::ranges::contains(root.dev_dependencies, dev.name, &Dependency::name)) {
                root.dev_dependencies.push_back(dev);
            }
        }
    }
    return root;
}

} // namespace cx

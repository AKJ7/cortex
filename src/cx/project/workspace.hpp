#pragma once

// Workspaces (roadmap 06): several packages with one cx.lock and one target/,
// resolved together.
//
// A workspace is resolved through a synthetic root package, `workspace` v0.0.0,
// whose dependencies are the members as path dependencies. Members are then
// ordinary native packages to the solver, so they can't disagree on a version.
// Each member is solved with all of its features on (as the root of a single
// package is), so cx.lock does not depend on which member is built.

#include "cx/project/manifest.hpp"
#include "cx/resolve/resolver.hpp"

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace cx {

/// The name of the synthetic root package; members may not use it.
inline constexpr std::string_view kWorkspaceRootName = "workspace";

struct Workspace {
    std::filesystem::path root; // the directory of the workspace's cx.toml
    Manifest manifest;          // that cx.toml (virtual: no package)
    std::vector<Manifest> members; // sorted by name; includes the root package unless virtual

    [[nodiscard]] const Manifest* find(std::string_view name) const;
};

/// Loads the workspace whose cx.toml is in `root`, and every member.
Result<Workspace> load_workspace(const std::filesystem::path& root);

/// Where a command runs.
struct Project {
    /// The package the current directory is in. Unset at a virtual workspace's root.
    std::optional<Manifest> package = std::nullopt;
    /// The enclosing workspace, if any.
    std::optional<Workspace> workspace = std::nullopt;
    /// The current directory is the workspace root (commands work on all members).
    bool at_workspace_root = false;

    /// The manifest whose cx.lock, target/ and [profile.*] count.
    [[nodiscard]] const Manifest& root_manifest() const {
        return workspace ? workspace->manifest : *package;
    }
};

/// Finds the package around `cwd`, and the workspace around it. A package inside a
/// workspace's directory that the workspace neither lists nor excludes is an error.
Result<Project> find_project(const std::filesystem::path& cwd);

/// What to build in a workspace: every member, or one with a feature selection.
struct MemberSelection {
    std::optional<std::string> member = std::nullopt; // nullopt: all members
    FeatureSelection features = {};    // applies to `member`
};

/// The synthetic root manifest that resolves `workspace`; see the file comment.
/// Fails if a selected feature doesn't exist (checked by resolve()).
Manifest workspace_root_manifest(const Workspace& workspace, const MemberSelection& selection);

/// Expands `workspace.members` against the directories under `root`.
Result<std::vector<std::filesystem::path>> member_directories(const std::filesystem::path& root,
                                                             const WorkspaceSpec& spec);

} // namespace cx

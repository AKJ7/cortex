#pragma once

// `cx tree`, `cx tree --invert` and `cx why`. Everything here reads a
// `Resolution` (what a build would use), so none of it resolves or changes cx.lock.
// The text is returned rather than printed, so tests can check it.

#include "cx/resolve/resolver.hpp"
#include "cx/support/error.hpp"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cx::tree {

struct TreeOptions {
    /// Levels below the first line to show; nullopt: all.
    std::optional<std::size_t> depth = std::nullopt;
    /// Also show, on each line, which features the edge to it turns on (`--features`).
    bool features = false;
    /// The top-level packages instead of the root's dependencies (a workspace member).
    std::vector<std::string> roots = {};
};

/// The dependency tree: the root line, its dependencies, then the `[dev-dependencies]`
/// and `[build-dependencies]` sections. A package already shown is marked `(*)`.
std::string format_tree(const Resolution& res, const TreeOptions& options = {});

/// `cx tree --invert NAME`: NAME, then everything that depends on it, up to the root.
/// Fails if NAME isn't part of the resolution.
Result<std::string> format_inverted(const Resolution& res, std::string_view name, const TreeOptions& options = {});

/// `cx why NAME` or `cx why NAME[FEATURE]`: the shortest path from the root to NAME,
/// one line per edge with the requirement that made it, and for a feature, what
/// enabled it. Fails if NAME isn't a dependency (or FEATURE isn't enabled).
Result<std::string> why(const Resolution& res, std::string_view spec);

/**
 * @brief What enables a package's feature, as `cx why NAME[FEATURE]` lists it.
 *
 * @param res The resolution
 * @param name The package
 * @param feature One of its enabled features
 * @return One line per reason, e.g. "its own feature `full` (full = [\"tls\"])"
 */
std::vector<std::string> enabled_by(const Resolution& res, std::string_view name, std::string_view feature);

/// How a dependency is declared, as it reads in cx.toml: `fmt = "^11"`,
/// `fmt = { git = "...", tag = "11.0.2" }`, `zlib = { system = true }`.
std::string format_declaration(const Dependency& dep);

} // namespace cx::tree

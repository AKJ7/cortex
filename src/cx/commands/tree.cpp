#include "cx/commands/tree.hpp"

#include "cx/formats/toml.hpp"
#include "cx/project/manifest.hpp"
#include "cx/support/term.hpp"

#include <algorithm>
#include <cstddef>
#include <deque>
#include <format>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace cx::tree {

namespace {

std::string bold(std::string_view text) { return term::paint(text, term::Style::Bold, term::Stream::Out); }
std::string dim(std::string_view text) { return term::paint(text, term::Style::Dim, term::Stream::Out); }

std::string toml_string(std::string_view text) { return toml::quote(text); }

std::string join(const std::vector<std::string>& items, std::string_view separator = ", ") {
    std::string out;
    for (const auto& item : items) {
        out += (out.empty() ? "" : std::string{separator}) + item;
    }
    return out;
}

enum class EdgeKind { Normal, Dev, Build };

/// One dependency edge of the resolution; `parent` may be the root.
struct Edge {
    std::string parent;
    std::string child;
    EdgeKind kind = EdgeKind::Normal;
};

bool is_root(const Resolution& res, std::string_view name) {
    return name == res.root.name && res.find(name) == nullptr;
}

bool is_workspace(const Resolution& res) { return !res.root.workspace_members.empty(); }

/// The root's edges (normal, build, then dev: the order `cx why` prefers paths in),
/// or a package's.
std::vector<Edge> children(const Resolution& res, const std::string& name) {
    std::vector<Edge> out;
    const auto add = [&](const std::vector<std::string>& names, EdgeKind kind) {
        for (const auto& child : names) {
            out.push_back({.parent = name, .child = child, .kind = kind});
        }
    };
    if (is_root(res, name)) {
        add(res.root_dependencies, EdgeKind::Normal);
        add(res.root_build_dependencies, EdgeKind::Build);
        add(res.root_dev_dependencies, EdgeKind::Dev);
    } else if (const auto* pkg = res.find(name)) {
        add(pkg->dependencies, EdgeKind::Normal);
        add(pkg->build_dependencies, EdgeKind::Build);
    }
    return out;
}

/// Every edge whose child is `name`, sorted by parent.
std::vector<Edge> parents(const Resolution& res, std::string_view name) {
    std::vector<Edge> out;
    const auto collect = [&](const std::string& parent) {
        for (auto& edge : children(res, parent)) {
            if (edge.child == name) {
                out.push_back(std::move(edge));
            }
        }
    };
    collect(res.root.name);
    for (const auto& pkg : res.packages) {
        collect(pkg.name);
    }
    std::ranges::sort(
        out, [](const Edge& a, const Edge& b) { return std::tie(a.parent, a.kind) < std::tie(b.parent, b.kind); });
    return out;
}

const Manifest* manifest_of(const Resolution& res, std::string_view name) {
    if (is_root(res, name)) {
        return &res.root;
    }
    const auto* pkg = res.find(name);
    return pkg != nullptr && pkg->manifest ? &*pkg->manifest : nullptr;
}

const std::vector<std::string>& features_of(const Resolution& res, std::string_view name) {
    static const std::vector<std::string> kNone;
    if (is_root(res, name)) {
        return res.root_features;
    }
    const auto* pkg = res.find(name);
    return pkg != nullptr ? pkg->features : kNone;
}

/// The edge's declaration in the parent's cx.toml (none for plain CMake packages,
/// whose dependencies come from the index).
const Dependency* declaration(const Resolution& res, const Edge& edge) {
    const auto* m = manifest_of(res, edge.parent);
    if (m == nullptr) {
        return nullptr;
    }
    const auto& list = edge.kind == EdgeKind::Dev     ? m->dev_dependencies
                       : edge.kind == EdgeKind::Build ? m->build_dependencies
                                                      : m->dependencies;
    auto it = std::ranges::find(list, edge.child, &Dependency::name);
    return it == list.end() ? nullptr : &*it;
}

std::string section_of(const Edge& edge, const Dependency* decl) {
    if (edge.kind == EdgeKind::Build) {
        return "build-dependencies";
    }
    return decl != nullptr ? dependency_section(*decl, edge.kind == EdgeKind::Dev)
                           : std::string{edge.kind == EdgeKind::Dev ? "dev-dependencies" : "dependencies"};
}

/// "png v1.6.43", or the root's name.
std::string short_name(const Resolution& res, std::string_view name) {
    if (is_root(res, name)) {
        return std::string{name};
    }
    const auto* pkg = res.find(name);
    if (pkg != nullptr && pkg->version) {
        return std::format("{} v{}", name, *pkg->version);
    }
    return std::string{name};
}

std::string describe(const ResolvedPackage& pkg) {
    if (pkg.kind == ResolvedPackage::Kind::System) {
        return bold(pkg.name) + " " + dim(std::format("(system: {})", pkg.declaration.system.package));
    }
    if (pkg.kind == ResolvedPackage::Kind::Vcpkg) {
        return bold(pkg.name) + " " + dim(std::format("(vcpkg: {})", pkg.declaration.vcpkg.port));
    }
    if (pkg.kind == ResolvedPackage::Kind::Conan) {
        return bold(pkg.name) + " " + dim(std::format("(conan: {})", pkg.declaration.conan.reference.to_string()));
    }
    if (pkg.kind == ResolvedPackage::Kind::Xmake) {
        return bold(pkg.name) + " " + dim(std::format("(xmake: {})", pkg.declaration.xmake.to_string()));
    }
    std::string out = bold(pkg.name);
    if (pkg.version) {
        out += std::format(" v{}", *pkg.version);
    }
    if (!pkg.features.empty()) {
        out += " " + term::paint(std::format("[{}]", join(pkg.features)), term::Style::Placeholder, term::Stream::Out);
    }
    if (pkg.declaration.kind == Dependency::Kind::Registry) {
        // Registry packages are the common case; no extra annotation.
    } else if (pkg.declaration.kind == Dependency::Kind::Git) {
        out += " " + dim(std::format("({} @ {})", pkg.declaration.git.url, pkg.commit.value_or("?").substr(0, 12)));
    } else {
        out += " " + dim(std::format("({})", pkg.source_dir.string()));
    }
    if (pkg.kind == ResolvedPackage::Kind::CMake) {
        out += " " + dim("[cmake]");
    } else if (pkg.kind == ResolvedPackage::Kind::Configure) {
        out += " " + dim("[configure]");
    } else if (pkg.kind == ResolvedPackage::Kind::SCons) {
        out += " " + dim("[scons]");
    }
    return out;
}

std::string root_line(const Resolution& res) {
    if (is_workspace(res)) {
        return std::format("{} {}", bold("workspace"), dim(std::format("({})", res.root.root.string())));
    }
    return std::format("{} v{} {}", bold(res.root.name), res.root.version,
                       dim(std::format("({})", res.root.root.string())));
}

std::string label(const Resolution& res, std::string_view name) {
    if (is_root(res, name)) {
        return is_workspace(res) ? bold("workspace") : std::format("{} v{}", bold(name), res.root.version);
    }
    const auto* pkg = res.find(name);
    return pkg != nullptr ? describe(*pkg) : bold(name);
}

std::string kind_note(EdgeKind kind) {
    switch (kind) {
    case EdgeKind::Normal: return "";
    case EdgeKind::Dev: return " " + dim("(dev)");
    case EdgeKind::Build: return " " + dim("(build)");
    }
    return "";
}

/// A feature of the child that an edge turns on: through the declaration's
/// `features = [...]` (`via` empty) or the parent's enabled feature `via`.
struct FeatureReason {
    std::string feature;
    std::string via;

    auto operator<=>(const FeatureReason&) const = default;
};

std::vector<FeatureReason> edge_features(const Resolution& res, const Edge& edge) {
    const auto* child = res.find(edge.child);
    if (child == nullptr) {
        return {};
    }
    std::set<FeatureReason> out;
    if (const auto* decl = declaration(res, edge)) {
        for (const auto& f : decl->features) {
            if (std::ranges::contains(child->features, f)) {
                out.insert({.feature = f, .via = ""});
            }
        }
    }
    if (const auto* m = manifest_of(res, edge.parent); m != nullptr && edge.kind != EdgeKind::Build) {
        for (const auto& enabled : features_of(res, edge.parent)) {
            auto it = m->features.find(enabled);
            if (it == m->features.end()) {
                continue;
            }
            for (const auto& item : it->second) {
                std::string_view rest = item;
                if (rest.starts_with(edge.child + "?/")) {
                    rest.remove_prefix(edge.child.size() + 2);
                } else if (rest.starts_with(edge.child + "/")) {
                    rest.remove_prefix(edge.child.size() + 1);
                } else {
                    continue;
                }
                // `dep/KEY=VALUE` is a CMake option, not a feature.
                if (!rest.contains('=') && std::ranges::contains(child->features, rest)) {
                    out.insert({.feature = std::string{rest}, .via = enabled});
                }
            }
        }
    }
    return {out.begin(), out.end()};
}

/// " (enables color via pretty, json)" for `--features`.
std::string features_note(const Resolution& res, const Edge& edge) {
    std::vector<std::string> parts;
    for (const auto& reason : edge_features(res, edge)) {
        parts.push_back(reason.via.empty() ? reason.feature : std::format("{} via {}", reason.feature, reason.via));
    }
    return parts.empty() ? "" : " " + dim(std::format("(enables {})", join(parts)));
}

/// " (overridden: ^2)" for an edge whose requirement `[resolver.overrides]` replaces.
std::string override_note(const Resolution& res, const Edge& edge) {
    const auto it = res.root.resolver.overrides.find(edge.child);
    if (it == res.root.resolver.overrides.end()) {
        return "";
    }
    // Only where the dependent's own requirement is different (or unknown).
    const auto* decl = declaration(res, edge);
    if (decl != nullptr &&
        (decl->kind != Dependency::Kind::Registry || decl->registry.versions == it->second.versions)) {
        return "";
    }
    return " " + dim(std::format("(overridden: {})", it->second.requirement));
}

void print_tree(const Resolution& res, const std::vector<Edge>& edges, const std::string& prefix, std::size_t level,
                const TreeOptions& options, std::set<std::string>& printed, std::string& out) {
    std::vector<const Edge*> shown;
    for (const auto& edge : edges) {
        if (res.find(edge.child) != nullptr) {
            shown.push_back(&edge);
        }
    }
    for (std::size_t i = 0; i < shown.size(); ++i) {
        const auto& edge = *shown[i];
        const bool last = i + 1 == shown.size();
        const auto* pkg = res.find(edge.child);
        const bool seen = printed.contains(pkg->name);
        const bool deeper = !options.depth || level < *options.depth;
        const auto below = children(res, pkg->name);
        out += std::format("{}{}{}{}{}{}\n", dim(prefix + (last ? "└── " : "├── ")), describe(*pkg),
                           edge.kind == EdgeKind::Build && !is_root(res, edge.parent) ? kind_note(edge.kind) : "",
                           override_note(res, edge), options.features ? features_note(res, edge) : "",
                           seen && deeper && !below.empty() ? " " + dim("(*)") : "");
        if (!seen && deeper) {
            printed.insert(pkg->name);
            print_tree(res, below, prefix + (last ? "    " : "│   "), level + 1, options, printed, out);
        }
    }
}

void print_inverted(const Resolution& res, std::string_view name, const std::string& prefix, std::size_t level,
                    const TreeOptions& options, std::set<std::string>& printed, std::string& out) {
    const auto edges = parents(res, name);
    for (std::size_t i = 0; i < edges.size(); ++i) {
        const auto& edge = edges[i];
        const bool last = i + 1 == edges.size();
        const bool seen = printed.contains(edge.parent);
        const bool deeper = !options.depth || level < *options.depth;
        const bool has_parents = !is_root(res, edge.parent);
        out += std::format("{}{}{}{}{}{}\n", dim(prefix + (last ? "└── " : "├── ")), label(res, edge.parent),
                           kind_note(edge.kind), override_note(res, edge),
                           options.features ? features_note(res, edge) : "",
                           seen && deeper && has_parents ? " " + dim("(*)") : "");
        if (!seen && deeper) {
            printed.insert(edge.parent);
            print_inverted(res, edge.parent, prefix + (last ? "    " : "│   "), level + 1, options, printed, out);
        }
    }
}

Error not_found(const Resolution& res, std::string_view name) {
    if (res.lockfile.find(name) != nullptr) {
        return Error{std::format("`{}` is in cx.lock, but this build doesn't use it: it is only a dependency on other "
                                 "platforms (try `--target <TRIPLE>`), or of a feature that is off",
                                 name)};
    }
    if (is_workspace(res)) {
        return Error{std::format("`{}` is not a dependency of the workspace", name)};
    }
    return Error{std::format("`{}` is not a dependency of `{}`", name, res.root.name)};
}

/// The edges from the root to `name`, shortest first (breadth-first search).
std::vector<Edge> shortest_path(const Resolution& res, const std::string& name) {
    std::map<std::string, Edge> via;
    std::set<std::string> visited{res.root.name};
    std::deque<std::string> queue{res.root.name};
    while (!queue.empty()) {
        auto current = std::move(queue.front());
        queue.pop_front();
        if (current == name) {
            break;
        }
        for (auto& edge : children(res, current)) {
            if (visited.insert(edge.child).second) {
                queue.push_back(edge.child);
                via.emplace(edge.child, std::move(edge));
            }
        }
    }
    std::vector<Edge> path;
    for (auto it = via.find(name); it != via.end(); it = via.find(path.back().parent)) {
        path.push_back(it->second);
    }
    std::ranges::reverse(path);
    return path;
}

/// "(png = "^1.6", [dependencies] of app)"
std::string requirement_note(const Resolution& res, const Edge& edge) {
    const auto* decl = declaration(res, edge);
    std::string text = decl != nullptr ? format_declaration(*decl) + ", " : "";
    text += std::format("[{}] of {}", section_of(edge, decl), short_name(res, edge.parent));
    return dim("(" + text + ")") + override_note(res, edge);
}

/// Why `feature` of `name` is on: one line per reason.
std::vector<std::string> feature_reasons(const Resolution& res, const std::string& name, const std::string& feature) {
    std::vector<std::string> out;
    for (const auto& edge : parents(res, name)) {
        for (const auto& reason : edge_features(res, edge)) {
            if (reason.feature != feature) {
                continue;
            }
            if (reason.via.empty()) {
                out.push_back(std::format("the declaration in [{}] of {} (`features = [{}]`)",
                                          section_of(edge, declaration(res, edge)), short_name(res, edge.parent),
                                          toml_string(feature)));
            } else {
                out.push_back(std::format("the feature `{}` of {} ({})", reason.via, short_name(res, edge.parent),
                                          toml_string(std::format("{}/{}", name, feature))));
            }
        }
    }
    if (const auto* m = manifest_of(res, name)) {
        for (const auto& enabled : features_of(res, name)) {
            auto it = m->features.find(enabled);
            if (it != m->features.end() && std::ranges::contains(it->second, feature)) {
                out.push_back(std::format("its own feature `{}` ({} = [{}])", enabled, enabled, toml_string(feature)));
            }
        }
    }
    if (feature == "default" || (is_root(res, name) && out.empty())) {
        out.emplace_back(is_root(res, name) ? "the command line (`--features`, or `default` unless "
                                              "`--no-default-features`)"
                                            : "`default-features`, which is on unless a dependent turns it off");
    }
    return out;
}

} // namespace

std::vector<std::string> enabled_by(const Resolution& res, std::string_view name, std::string_view feature) {
    return feature_reasons(res, std::string{name}, std::string{feature});
}

std::string format_declaration(const Dependency& dep) {
    std::vector<std::string> fields;
    switch (dep.kind) {
    case Dependency::Kind::Registry:
        if (!dep.registry.registry && dep.features.empty()) {
            return std::format("{} = {}", dep.name, toml_string(dep.registry.requirement));
        }
        fields.push_back("version = " + toml_string(dep.registry.requirement));
        if (dep.registry.registry) {
            fields.push_back("registry = " + toml_string(*dep.registry.registry));
        }
        break;
    case Dependency::Kind::Git:
        fields.push_back("git = " + toml_string(dep.git.url));
        if (dep.git.tag) {
            fields.push_back("tag = " + toml_string(*dep.git.tag));
        } else if (dep.git.branch) {
            fields.push_back("branch = " + toml_string(*dep.git.branch));
        } else if (dep.git.rev) {
            fields.push_back("rev = " + toml_string(*dep.git.rev));
        }
        break;
    case Dependency::Kind::Path: fields.push_back("path = " + toml_string(dep.path.path.generic_string())); break;
    case Dependency::Kind::System: fields.emplace_back("system = true"); break;
    case Dependency::Kind::Vcpkg: fields.emplace_back("vcpkg = true"); break;
    case Dependency::Kind::Conan: fields.push_back("conan = " + toml_string(dep.conan.reference.to_string())); break;
    case Dependency::Kind::Xmake: fields.push_back("xmake = " + toml_string(dep.xmake.to_string())); break;
    }
    if (!dep.features.empty()) {
        std::vector<std::string> list;
        for (const auto& f : dep.features) {
            list.push_back(toml_string(f));
        }
        fields.push_back(std::format("features = [{}]", join(list)));
    }
    return std::format("{} = {{ {} }}", dep.name, join(fields));
}

std::string format_tree(const Resolution& res, const TreeOptions& options) {
    std::string out = root_line(res) + "\n";
    std::set<std::string> printed;
    if (!options.roots.empty() || is_workspace(res)) {
        // A workspace's members are the roots of its tree.
        std::vector<Edge> edges;
        for (const auto& name : options.roots.empty() ? res.root_dependencies : options.roots) {
            edges.push_back({.parent = res.root.name, .child = name, .kind = EdgeKind::Normal});
        }
        print_tree(res, edges, "", 1, options, printed, out);
        return out;
    }
    std::vector<Edge> normal;
    std::vector<Edge> dev;
    std::vector<Edge> build;
    for (auto& edge : children(res, res.root.name)) {
        auto& list = edge.kind == EdgeKind::Dev ? dev : edge.kind == EdgeKind::Build ? build : normal;
        list.push_back(std::move(edge));
    }
    print_tree(res, normal, "", 1, options, printed, out);
    if (!dev.empty()) {
        out += std::format("\n{}\n", term::paint("[dev-dependencies]", term::Style::Header, term::Stream::Out));
        print_tree(res, dev, "", 1, options, printed, out);
    }
    if (!build.empty()) {
        out += std::format("\n{}\n", term::paint("[build-dependencies]", term::Style::Header, term::Stream::Out));
        print_tree(res, build, "", 1, options, printed, out);
    }
    return out;
}

Result<std::string> format_inverted(const Resolution& res, std::string_view name, const TreeOptions& options) {
    if (res.find(name) == nullptr) {
        if (is_root(res, name)) {
            return root_line(res) + "\n";
        }
        return std::unexpected(not_found(res, name));
    }
    std::string out = label(res, name) + "\n";
    std::set<std::string> printed;
    print_inverted(res, name, "", 1, options, printed, out);
    return out;
}

Result<std::string> why(const Resolution& res, std::string_view spec) {
    std::string name{spec};
    std::optional<std::string> feature;
    if (auto open = spec.find('['); open != std::string_view::npos) {
        if (!spec.ends_with(']') || open == 0 || open + 2 >= spec.size()) {
            return fail("invalid package `{}`: use `NAME` or `NAME[FEATURE]`", spec);
        }
        name = spec.substr(0, open);
        feature = std::string{spec.substr(open + 1, spec.size() - open - 2)};
    }
    if (!is_root(res, name) && res.find(name) == nullptr) {
        return std::unexpected(not_found(res, name));
    }
    if (feature && !std::ranges::contains(features_of(res, name), *feature)) {
        const auto& enabled = features_of(res, name);
        return fail("`{}` is a dependency, but its feature `{}` is not enabled{}", name, *feature,
                    enabled.empty() ? std::string{" (it has none enabled)"}
                                    : std::format(" (enabled: {})", join(enabled)));
    }
    std::string out = root_line(res) + "\n";
    std::string indent;
    for (const auto& edge : shortest_path(res, name)) {
        out += std::format("{}{} {}\n", dim(indent + "└── "), label(res, edge.child), requirement_note(res, edge));
        indent += "    ";
    }
    if (feature) {
        out += std::format("\n{} is enabled by:\n", bold(std::format("{}[{}]", name, *feature)));
        for (const auto& reason : feature_reasons(res, name, *feature)) {
            out += std::format("  - {}\n", reason);
        }
    }
    return out;
}

} // namespace cx::tree

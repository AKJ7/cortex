/**
 * @file upgrade.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief `cx upgrade`: which requirements change, and how each is rewritten.
 */
#include "cx/commands/upgrade.hpp"

#include "cx/resolve/version_set.hpp"

#include <algorithm>
#include <cstddef>
#include <format>
#include <functional>
#include <map>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cx::upgrade {

namespace {

std::string_view trim(std::string_view s) {
    const auto first = s.find_first_not_of(" \t");
    if (first == std::string_view::npos) {
        return {};
    }
    return s.substr(first, s.find_last_not_of(" \t") - first + 1);
}

/// The comparison operator a comparator starts with ("" for a bare version).
std::string_view operator_of(std::string_view comparator) {
    for (std::string_view op : {">=", "<=", "^", "~", "=", ">", "<"}) {
        if (comparator.starts_with(op)) {
            return op;
        }
    }
    return "";
}

/// `*`, `1.*` and `1.x`: a wildcard part.
bool is_wildcard(std::string_view version) {
    for (auto part : version | std::views::split('.')) {
        const std::string_view text{part.begin(), part.end()};
        if (text == "*" || text == "x" || text == "X") {
            return true;
        }
    }
    return version.empty();
}

} // namespace

std::vector<Declaration> declarations(const Manifest& manifest, const std::string& member) {
    std::vector<Declaration> out;
    const auto add = [&](const Dependency& dep, std::string section) {
        if (dep.kind == Dependency::Kind::Registry && !dep.inherited) {
            out.push_back({.manifest = manifest.manifest_path(),
                           .section = std::move(section),
                           .member = member,
                           .name = dep.name,
                           .requirement = dep.registry.requirement});
        }
    };
    if (manifest.workspace) {
        for (const auto& dep : manifest.workspace->dependencies) {
            if (dep.kind == Dependency::Kind::Registry) {
                out.push_back({.manifest = manifest.manifest_path(),
                               .section = "workspace.dependencies",
                               .member = "",
                               .name = dep.name,
                               .requirement = dep.registry.requirement});
            }
        }
    }
    for (const auto& dep : manifest.dependencies) {
        add(dep, dependency_section(dep, false));
    }
    for (const auto& dep : manifest.dev_dependencies) {
        add(dep, dependency_section(dep, true));
    }
    for (const auto& dep : manifest.build_dependencies) {
        add(dep, "build-dependencies");
    }
    return out;
}

Result<std::optional<std::string>> raise_requirement(std::string_view requirement, const Version& target, bool named) {
    auto before = VersionSet::parse_requirement(requirement);
    if (!before) {
        return forward_error(before);
    }
    const auto text = trim(requirement);
    const auto version = target.to_string();
    std::optional<std::string> raised;
    if (text.find(',') != std::string_view::npos) {
        if (!named) {
            return std::optional<std::string>{};
        }
        if (!before->contains(target)) {
            raised = "^" + version;
        } else {
            // Keep the upper bound: replace the lower one, or add one.
            std::string out;
            bool lower = false;
            for (auto part : text | std::views::split(',')) {
                auto comparator = trim(std::string_view{part.begin(), part.end()});
                const auto op = operator_of(comparator);
                if (op == ">=" || op == ">") {
                    out += (out.empty() ? "" : ", ") + std::format(">={}", version);
                    lower = true;
                } else {
                    out += (out.empty() ? "" : ", ") + std::string{comparator};
                }
            }
            raised = lower ? out : std::format(">={}, {}", version, out);
        }
    } else {
        const auto op = operator_of(text);
        if (is_wildcard(trim(text.substr(op.size())))) {
            return std::optional<std::string>{};
        }
        if (op == "<" || op == "<=" || op == ">") {
            if (!named) {
                return std::optional<std::string>{};
            }
            raised = "^" + version;
        } else if (op == "=") {
            if (!named) {
                return std::optional<std::string>{};
            }
            raised = "=" + version;
        } else {
            raised = std::string{op} + version;
        }
    }
    auto after = VersionSet::parse_requirement(*raised);
    if (!after) {
        return forward_error(after);
    }
    if (*after == *before) {
        return std::optional<std::string>{};
    }
    return raised;
}

Result<Plan> plan(const std::vector<Declaration>& declarations, const std::vector<discover::OutdatedRow>& rows,
                  const Options& options) {
    // One version per package in the graph: any row of a name has its versions.
    std::map<std::string, std::reference_wrapper<const discover::OutdatedRow>> by_name;
    for (const auto& row : rows) {
        by_name.emplace(row.name, std::cref(row));
    }
    const auto parse = [](const std::optional<std::string>& text) -> std::optional<Version> {
        if (!text) {
            return std::nullopt;
        }
        auto parsed = Version::parse(*text);
        return parsed ? std::optional{*parsed} : std::nullopt;
    };
    Plan out;
    for (const auto& d : declarations) {
        const bool named = std::ranges::contains(options.names, d.name);
        if (!options.names.empty() && !named) {
            continue;
        }
        const auto row = by_name.find(d.name);
        if (row == by_name.end()) {
            continue;
        }
        auto allowed = VersionSet::parse_requirement(d.requirement);
        if (!allowed) {
            return forward_error(allowed);
        }
        const auto compatible = parse(row->second.get().compatible);
        const auto latest = parse(row->second.get().latest);
        std::optional<Version> target = compatible;
        bool incompatible = false;
        if (latest && !allowed->contains(*latest) && (!compatible || *latest > *compatible)) {
            if (options.incompatible) {
                target = latest;
                incompatible = true;
            } else {
                auto would = raise_requirement(d.requirement, *latest, named);
                if (!would) {
                    return forward_error(would);
                }
                if (*would) {
                    out.held_back.push_back({.declaration = d, .requirement = **would, .incompatible = true});
                }
            }
        }
        if (!target) {
            continue;
        }
        auto raised = raise_requirement(d.requirement, *target, named);
        if (!raised) {
            return forward_error(raised);
        }
        if (*raised) {
            out.changes.push_back({.declaration = d, .requirement = **raised, .incompatible = incompatible});
        }
    }
    return out;
}

} // namespace cx::upgrade

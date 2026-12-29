/**
 * @file links.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Native library identity (`links`).
 */
#include "cx/resolve/links.hpp"

#include "cx/resolve/resolver.hpp"

#include <algorithm>
#include <deque>
#include <format>
#include <map>
#include <optional>
#include <utility>

namespace cx::links {
namespace {

/// The packages reachable from `start` through normal dependencies, each with the shortest path to it.
/// `start` holds the first packages and the paths up to them.
std::map<std::string, std::string> reachable(const Resolution& res,
                                             const std::vector<std::pair<std::string, std::string>>& start) {
    std::map<std::string, std::string> paths;
    std::deque<std::string> queue;
    const auto visit = [&](const std::string& name, const std::string& before) {
        if (paths.emplace(name, before.empty() ? name : before + " -> " + name).second) {
            queue.push_back(name);
        }
    };
    for (const auto& [name, before] : start) {
        visit(name, before);
    }
    while (!queue.empty()) {
        const auto name = std::move(queue.front());
        queue.pop_front();
        if (const auto* pkg = res.find(name); pkg != nullptr) {
            for (const auto& dep : pkg->dependencies) {
                visit(dep, paths[name]);
            }
        }
    }
    return paths;
}

} // namespace

bool is_valid_name(std::string_view name) {
    return !name.empty() && std::ranges::all_of(name, [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '_' ||
               c == '+' || c == '-';
    });
}

std::string describe(const ResolvedPackage& pkg) {
    const auto& decl = pkg.declaration;
    switch (pkg.kind) {
    case ResolvedPackage::Kind::System: return std::format("the system package `{}`", decl.system.package);
    case ResolvedPackage::Kind::Vcpkg: return std::format("the vcpkg port `{}`", decl.vcpkg.port);
    case ResolvedPackage::Kind::Conan: return std::format("`{}` from Conan", decl.conan.reference.to_string());
    case ResolvedPackage::Kind::Xmake: return std::format("`{}` from xmake", decl.xmake.to_string());
    default: break;
    }
    const auto version = pkg.version ? " " + pkg.version->to_string() : std::string{};
    switch (decl.kind) {
    case Dependency::Kind::Registry: return std::format("`{}`{} from the registry", pkg.name, version);
    case Dependency::Kind::Git: return std::format("`{}`{} from `{}`", pkg.name, version, decl.git.url);
    case Dependency::Kind::Path:
        return std::format("`{}`{} from the path `{}`", pkg.name, version, decl.path.path.generic_string());
    default: return std::format("`{}`{}", pkg.name, version);
    }
}

std::string clash(std::string_view library, const std::vector<std::string>& copies, std::string_view advice) {
    std::string list;
    for (std::size_t i = 0; i < copies.size(); ++i) {
        list += (i == 0 ? "" : i + 1 == copies.size() ? ", and " : ", ") + copies[i];
    }
    return std::format("`{}` may be linked twice: {}; two copies of a library in one program can fail to link or "
                       "misbehave; {}",
                       library, list, advice);
}

Result<void> check(const Resolution& res) {
    // The synthetic root of a workspace says nothing in a path: start at the members.
    const auto root = res.root.is_workspace_resolution() ? std::string{} : res.root.name;
    std::vector<std::pair<std::string, std::string>> target;
    std::vector<std::pair<std::string, std::string>> host;
    for (const auto* list : {&res.root_dependencies, &res.root_dev_dependencies}) {
        for (const auto& name : *list) {
            target.emplace_back(name, root);
        }
    }
    const auto linked = reachable(res, target);
    for (const auto& name : res.root_build_dependencies) {
        host.emplace_back(name, root);
    }
    for (const auto& pkg : res.packages) {
        for (const auto& name : pkg.build_dependencies) {
            const auto path = linked.find(pkg.name);
            host.emplace_back(name, path != linked.end() ? path->second : pkg.name);
        }
    }
    const auto run = reachable(res, host);

    for (const auto* build : {&linked, &run}) {
        std::map<std::string, std::vector<std::string>> claims; // native library -> who provides it, and why
        if (build == &linked && res.root.links) {
            claims[*res.root.links].push_back(std::format("`{}` itself", res.root.name));
        }
        for (const auto& [name, path] : *build) {
            if (const auto* pkg = res.find(name); pkg != nullptr && pkg->links) {
                claims[*pkg->links].push_back(std::format("{} ({})", describe(*pkg), path));
            }
        }
        for (const auto& [library, packages] : claims) {
            if (packages.size() > 1) {
                return fail_kind(
                    ErrorKind::Resolution, "{}",
                    clash(library, packages,
                          std::format("they all say `links = \"{}\"`, so keep only one of them", library)));
            }
        }
    }
    return {};
}

} // namespace cx::links

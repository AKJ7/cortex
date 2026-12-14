/**
 * @file build_model.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Package layouts and public dependencies, shared by the CMake and Ninja backends.
 */
#include "cx/buildsys/build_model.hpp"

#include "cx/buildsys/visibility.hpp"
#include "cx/support/term.hpp"

#include <algorithm>
#include <format>
#include <optional>
#include <string>
#include <vector>

namespace cx::build_model {

Result<std::map<std::string, PackageLayout>> scan_layouts(const Resolution& resolution, bool with_root) {
    std::map<std::string, PackageLayout> layouts;
    const auto add = [&](const std::string& name, const Manifest& manifest,
                         const std::vector<std::string>& features) -> Result<void> {
        return scan_layout(manifest).transform([&](PackageLayout layout) {
            add_generated_sources(layout, manifest, generated_dir(resolution.root.target_dir(), name));
            // GPU sources behind features that are off aren't built, and need no toolkit.
            drop_disabled_gpu_sources(layout, manifest, features);
            layouts.emplace(name, std::move(layout));
        });
    };
    // A workspace's synthetic root has no sources of its own.
    auto result = resolution.root.is_workspace_resolution() || !with_root
                      ? Result<void>{}
                      : add(resolution.root.name, resolution.root, resolution.root_features);
    for (const auto& pkg : resolution.packages) {
        if (pkg.kind == ResolvedPackage::Kind::Native && pkg.manifest) {
            result = std::move(result).and_then([&] { return add(pkg.name, *pkg.manifest, pkg.features); });
        }
    }
    return std::move(result).transform([&] { return std::move(layouts); });
}

Result<std::set<std::string>> public_dependencies(const Resolution& resolution, const Manifest& m,
                                                  const PackageLayout& layout, const std::vector<std::string>& deps,
                                                  bool warn) {
    std::set<std::string> out;
    std::optional<std::vector<visibility::Include>> includes;
    for (const auto& dep_name : deps) {
        const auto declared = std::ranges::find(m.dependencies, dep_name, &Dependency::name);
        if (declared != m.dependencies.end() && declared->is_public) {
            if (*declared->is_public) {
                out.insert(dep_name);
            }
            continue;
        }
        const auto* dep = resolution.find(dep_name);
        if (dep == nullptr || !layout.has_include_dir) {
            continue;
        }
        if (!includes) {
            auto scanned = visibility::public_includes(m.root / "include");
            if (!scanned) {
                return forward_error(scanned);
            }
            includes = std::move(*scanned);
        }
        const auto headers = visibility::headers_of(*dep);
        const auto used = std::ranges::find_if(
            *includes, [&](const visibility::Include& inc) { return visibility::belongs_to(inc.path, headers); });
        if (used == includes->end()) {
            continue;
        }
        out.insert(dep_name);
        if (warn) {
            term::warn(std::format("`include/{}` includes `<{}>` from `{}`, so `{}` is linked as a public "
                                   "dependency; say so in `{}`: `{} = {{ ..., public = true }}`",
                                   used->header, used->path, dep_name, dep_name, m.manifest_path().string(), dep_name));
        }
    }
    return out;
}

} // namespace cx::build_model

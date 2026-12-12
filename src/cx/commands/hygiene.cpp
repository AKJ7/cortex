/**
 * @file hygiene.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Unused dependencies and feature combinations (roadmap 67).
 */
#include "cx/commands/hygiene.hpp"

#include <algorithm>
#include <deque>
#include <format>
#include <functional>
#include <set>
#include <string_view>
#include <utility>

namespace cx::hygiene {

namespace {

bool is_optional_dependency(const Manifest& manifest, std::string_view name) {
    return std::ranges::any_of(manifest.dependencies,
                               [&](const Dependency& d) { return d.optional && d.name == name; });
}

/// A feature whose items are all other features: a group, which some combination of
/// the others already covers.
bool only_enables_features(const Manifest& manifest, const std::vector<std::string>& items) {
    return !items.empty() && std::ranges::all_of(items, [&](const std::string& item) {
        return manifest.features.contains(item) && !is_optional_dependency(manifest, item);
    });
}

/// Calls `visit` with every subset of `items` of `size` elements, in lexicographic order.
void subsets(const std::vector<std::string>& items, std::size_t size,
             const std::function<void(const std::vector<std::string>&)>& visit) {
    std::vector<std::size_t> index(size);
    for (std::size_t i = 0; i < size; ++i) {
        index[i] = i;
    }
    if (size > items.size()) {
        return;
    }
    while (true) {
        std::vector<std::string> chosen;
        for (const auto i : index) {
            chosen.push_back(items[i]);
        }
        visit(chosen);
        // The rightmost index that can still move right.
        std::size_t k = size;
        while (k > 0 && index[k - 1] == items.size() - size + (k - 1)) {
            --k;
        }
        if (k == 0) {
            return;
        }
        ++index[k - 1];
        for (std::size_t j = k; j < size; ++j) {
            index[j] = index[j - 1] + 1;
        }
    }
}

} // namespace

std::vector<std::string> leaf_features(const Manifest& manifest) {
    std::set<std::string> out;
    for (const auto& [feature, items] : manifest.features) {
        if (feature != "default" && !only_enables_features(manifest, items)) {
            out.insert(feature);
        }
    }
    for (const auto& dep : manifest.dependencies) {
        if (dep.optional) {
            out.insert(dep.name);
        }
    }
    return {out.begin(), out.end()};
}

std::vector<std::string> enabled_features(const Manifest& manifest, const FeatureSet& set) {
    std::set<std::string> on;
    if (set.all) {
        for (const auto& [feature, _] : manifest.features) {
            on.insert(feature);
        }
        for (const auto& dep : manifest.dependencies) {
            if (dep.optional) {
                on.insert(dep.name);
            }
        }
        return {on.begin(), on.end()};
    }
    std::deque<std::string> queue{set.features.begin(), set.features.end()};
    while (!queue.empty()) {
        auto feature = std::move(queue.front());
        queue.pop_front();
        if (!on.insert(feature).second) {
            continue;
        }
        const auto it = manifest.features.find(feature);
        if (it == manifest.features.end()) {
            continue; // an optional dependency
        }
        for (const auto& item : it->second) {
            if (item.starts_with("dep:")) {
                queue.push_back(item.substr(4));
            } else if (const auto slash = item.find('/'); slash != std::string::npos) {
                // "dep/feature" turns an optional `dep` on; "dep?/feature" never does.
                if (slash > 0 && item[slash - 1] != '?' && is_optional_dependency(manifest, item.substr(0, slash))) {
                    queue.push_back(item.substr(0, slash));
                }
            } else {
                queue.push_back(item);
            }
        }
    }
    return {on.begin(), on.end()};
}

std::vector<FeatureSet> feature_sets(const Manifest& manifest, Combinations combinations,
                                     std::optional<std::size_t> depth) {
    const auto leaves = leaf_features(manifest);
    std::vector<FeatureSet> candidates{FeatureSet{}};
    if (combinations == Combinations::EachFeature) {
        for (const auto& feature : leaves) {
            candidates.push_back(FeatureSet{.features = {feature}});
        }
    } else {
        const auto largest = std::min(depth.value_or(leaves.size()), leaves.size());
        for (std::size_t size = 1; size <= largest; ++size) {
            subsets(leaves, size, [&](const std::vector<std::string>& chosen) {
                candidates.push_back(FeatureSet{.features = chosen});
            });
        }
    }
    candidates.push_back(FeatureSet{.all = true});

    std::vector<FeatureSet> out;
    std::set<std::vector<std::string>> seen;
    for (auto& set : candidates) {
        if (!set.all && std::ranges::contains(manifest.metadata_cx.skip_feature_sets, set.features)) {
            continue;
        }
        if (!seen.insert(enabled_features(manifest, set)).second) {
            continue; // the same features as an earlier set, once implied ones are on
        }
        out.push_back(std::move(set));
    }
    return out;
}

std::string flags(const FeatureSet& set) {
    if (set.all) {
        return "--all-features";
    }
    std::string out = "--no-default-features";
    if (!set.features.empty()) {
        out += " --features ";
        for (std::size_t i = 0; i < set.features.size(); ++i) {
            out += (i == 0 ? "" : ",") + set.features[i];
        }
    }
    return out;
}

FeatureSelection selection(const FeatureSet& set) {
    return FeatureSelection{.features = set.all ? std::vector<std::string>{} : set.features,
                            .no_default_features = !set.all,
                            .all_features = set.all};
}

Result<std::vector<std::string>> package_includes(const Manifest& manifest,
                                                  const std::vector<std::filesystem::path>& extra_dirs) {
    std::vector<std::filesystem::path> dirs;
    for (std::string_view dir : {"include", "src", "tests", "examples", "benches", "fuzz"}) {
        dirs.push_back(manifest.root / dir);
    }
    for (const auto& dir : manifest.build.include_dirs) {
        dirs.push_back(manifest.root / dir);
    }
    dirs.insert(dirs.end(), extra_dirs.begin(), extra_dirs.end());
    std::set<std::string> out;
    for (const auto& dir : dirs) {
        auto found = visibility::public_includes(dir);
        if (!found) {
            return forward_error(found);
        }
        for (auto& include : *found) {
            out.insert(std::move(include.path));
        }
    }
    return std::vector<std::string>{out.begin(), out.end()};
}

std::vector<Unused> unused_dependencies(const Manifest& manifest, const std::vector<std::string>& includes,
                                        const std::map<std::string, visibility::DependencyHeaders>& headers) {
    std::vector<Unused> out;
    const auto check = [&](const std::vector<Dependency>& deps, bool dev) {
        for (const auto& dep : deps) {
            if (std::ranges::contains(manifest.metadata_cx.used_dependencies, dep.name) ||
                std::ranges::contains(out, dep.name, &Unused::name)) {
                continue;
            }
            const auto it = headers.find(dep.name);
            if (it == headers.end() || !visibility::has_known_headers(it->second)) {
                continue; // used only for linking, or its headers are somewhere cx doesn't look
            }
            const bool used = std::ranges::any_of(
                includes, [&](const std::string& include) { return visibility::belongs_to(include, it->second); });
            if (!used) {
                out.push_back({.name = dep.name, .section = dependency_section(dep, dev)});
            }
        }
    };
    check(manifest.dependencies, false);
    check(manifest.dev_dependencies, true);
    return out;
}

std::string unused_message(const std::string& package, const Unused& unused) {
    const bool dev = unused.section.find("dev-dependencies") != std::string::npos;
    return std::format("dependency `{0}` seems unused by `{1}`: none of its headers is included in its files\n"
                       "  help: remove it with `cx remove {2}{0}`, or keep it with\n"
                       "        `[package.metadata.cx] used-dependencies = [\"{0}\"]`",
                       unused.name, package, dev ? "--dev " : "");
}

} // namespace cx::hygiene

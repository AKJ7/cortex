/**
 * @file provider.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief The solver's view of registry, git and path sources, and the feature pass after solving.
 */
#include "cx/registry/provider.hpp"

#include "cx/buildsys/firmware.hpp"
#include "cx/buildsys/foreign.hpp"
#include "cx/commands/vendor.hpp"
#include "cx/config/config.hpp"
#include "cx/fetch/git.hpp"
#include "cx/fetch/patch.hpp"
#include "cx/project/cfg.hpp"
#include "cx/resolve/links.hpp"
#include "cx/support/fs.hpp"
#include "cx/support/term.hpp"

#include <algorithm>
#include <deque>
#include <functional>
#include <ranges>

namespace cx::registry {

using solver::kRoot;
using solver::PackageId;
using solver::Requirement;

namespace {

std::string describe_source(const Dependency& dep, const std::string& source) {
    if (dep.kind == Dependency::Kind::Registry) {
        return std::format("{} from {}", dep.registry.requirement, source);
    }
    return source;
}

/// An index dependency as a manifest-style registry dependency.
Result<Dependency> from_index(const IndexDependency& d, const std::optional<std::string>& registry) {
    return VersionSet::parse_requirement(d.requirement).transform([&](VersionSet set) {
        Dependency dep;
        dep.name = d.name;
        dep.kind = Dependency::Kind::Registry;
        dep.registry = {.requirement = d.requirement, .versions = std::move(set), .registry = registry};
        dep.optional = d.optional;
        dep.features = d.features;
        dep.default_features = d.default_features;
        dep.platform = d.platform;
        return dep;
    });
}

/// Splits a feature item into the dependency it names (if any) and the dependency
/// feature it enables: "dep:x" -> (x, -), "x/f" -> (x, f), "x?/f" -> (x, f, weak),
/// "f" -> (f, -). "x/KEY=VALUE" sets a CMake option of a plain CMake dependency.
struct FeatureItem {
    std::string name;
    std::optional<std::string> dep_feature;
    bool explicit_dep = false; // "dep:x"
    bool weak = false;         // "x?/f": only if `x` is enabled anyway

    [[nodiscard]] bool is_cmake_option() const { return dep_feature && dep_feature->find('=') != std::string::npos; }
};

FeatureItem split_item(const std::string& item) {
    if (item.starts_with("dep:")) {
        return {item.substr(4), std::nullopt, true, false};
    }
    if (const auto split = split_package_item(item)) {
        const bool weak = split->first.ends_with('?');
        return {std::string{split->first.substr(0, split->first.size() - (weak ? 1 : 0))}, std::string{split->second},
                false, weak};
    }
    return {item, std::nullopt, false, false};
}

} // namespace

// --- Meta -------------------------------------------------------------------

const Dependency* Provider::Meta::find(std::string_view dep) const {
    for (const auto* list : {&dependencies, &dev_dependencies}) {
        if (auto it = std::ranges::find(*list, dep, &Dependency::name); it != list->end()) {
            return &*it;
        }
    }
    return nullptr;
}

bool Provider::Meta::defines(std::string_view feature) const {
    if (feature == "default") {
        return true; // an undefined `default` feature simply enables nothing
    }
    if (!has_features) {
        return false;
    }
    if (features.contains(std::string{feature})) {
        return true;
    }
    const auto* dep = find(feature);
    return dep != nullptr && dep->optional;
}

std::vector<std::string> Provider::Meta::items(std::string_view feature) const {
    if (auto it = features.find(std::string{feature}); it != features.end()) {
        return it->second;
    }
    if (const auto* dep = find(feature); dep != nullptr && dep->optional) {
        return {"dep:" + std::string{feature}}; // an optional dependency is a feature of the same name
    }
    return {};
}

// --- packages and sources ---------------------------------------------------

Provider::Provider(const Manifest& root, Lockfile lock, ResolveOptions options, Lockfile previous)
    : root_(root), lock_(std::move(lock)), options_(std::move(options)), previous_(std::move(previous)),
      dates_(DateFilter::of(root, options_)) {
    packages_.emplace_back().name = root.name;
    // The root's Conan and xmake packages with an exact version stand in for every other
    // declaration of their names. Platform-specific ones don't: other packages would lose the dependency
    // on the platforms the root's condition leaves out.
    for (const auto* list : {&root.dependencies, &root.dev_dependencies}) {
        for (const auto& dep : *list) {
            if (dep.platform || (dep.kind != Dependency::Kind::Conan && dep.kind != Dependency::Kind::Xmake)) {
                continue;
            }
            if (auto version = exact_external_version(dep)) {
                external_overrides_.try_emplace(dep.name, dep, std::move(*version));
            }
        }
    }
}

bool Provider::is_external_override(const std::string& name) const {
    return std::ranges::any_of(packages_,
                               [&](const Package& p) { return !p.base && p.external_override && p.name == name; });
}

PackageId Provider::intern(const std::string& name) {
    for (std::size_t i = 0; i < packages_.size(); ++i) {
        if (!packages_[i].base && packages_[i].name == name) {
            return static_cast<PackageId>(i);
        }
    }
    packages_.emplace_back().name = name;
    return static_cast<PackageId>(packages_.size() - 1);
}

PackageId Provider::feature_package(PackageId base, const std::string& feature) {
    for (std::size_t i = 0; i < packages_.size(); ++i) {
        if (packages_[i].base == base && packages_[i].feature == feature) {
            return static_cast<PackageId>(i);
        }
    }
    const auto name = std::format("{}[{}]", packages_[base].name, feature);
    Package& pkg = packages_.emplace_back();
    pkg.name = name;
    pkg.base = base;
    pkg.feature = feature;
    return static_cast<PackageId>(packages_.size() - 1);
}

std::string Provider::name(PackageId package) const { return packages_[package].name; }

VersionSet Provider::range_of(const Dependency& dep) const {
    if (dep.kind != Dependency::Kind::Registry) {
        return VersionSet::full();
    }
    // An override replaces the requirement on every edge, the root's own included.
    const auto it = root_.resolver.overrides.find(dep.name);
    return it != root_.resolver.overrides.end() ? it->second.versions : dep.registry.versions;
}

std::string Provider::origin_of(const Dependency& dep) const {
    if (dep.kind != Dependency::Kind::Registry || !root_.resolver.overrides.contains(dep.name)) {
        return {};
    }
    return std::format("`[resolver.overrides] {}` in cx.toml", dep.name);
}

std::vector<solver::Constraint> Provider::constraints(PackageId package) const {
    std::vector<solver::Constraint> out;
    const auto& pkg = packages_[package];
    if (package == kRoot || pkg.base) {
        return out; // a feature package follows its base's version
    }
    if (const auto it = root_.resolver.constraints.find(pkg.name); it != root_.resolver.constraints.end()) {
        out.push_back({.allowed = it->second.versions,
                       .origin = std::format("`[resolver.constraints] {}` in cx.toml", pkg.name)});
    }
    if (options_.precise && options_.precise->first == pkg.name) {
        out.push_back({.allowed = VersionSet::exact(options_.precise->second),
                       .origin = std::format("`cx update {} --precise {}`", pkg.name, options_.precise->second)});
    }
    return out;
}

Result<Index*> Provider::index_for(const std::optional<std::string>& registry) {
    const auto vendor_dir = config::current().vendor_dir();
    // With vendored sources, the registry's URL (for the lockfile) comes from the vendor
    // directory, so a build needs no registry configuration at all.
    auto found_url = [&]() -> Result<std::string> {
        if (!vendor_dir) {
            auto url = registry_url(registry);
            // A dry run without a configured registry still finds the staged versions.
            return !url && !registry && options_.staging ? Result<std::string>{options_.staging->url} : url;
        }
        return vendor::registry_urls(*vendor_dir).and_then([&](const auto& urls) -> Result<std::string> {
            if (auto it = urls.find(config::registry_name(registry)); it != urls.end()) {
                return it->second;
            }
            return registry_url(registry);
        });
    }();
    return std::move(found_url).and_then([&](const std::string& url) -> Result<Index*> {
        if (auto it = indexes_.find(url); it != indexes_.end()) {
            return &it->second;
        }
        const auto choose = [this](const std::string& source) {
            return [this, source](const std::string& name,
                                  std::span<const IndexVersion> revisions) -> const IndexVersion& {
                return choose_revision(name, source, revisions);
            };
        };
        if (vendor_dir) {
            return Index::open_vendored(url, *vendor_dir).transform([&](Index index) {
                index.choose_revisions(choose(index.source_id()));
                return &indexes_.emplace(url, std::move(index)).first->second;
            });
        }
        std::vector<signing::PublicKey> keys;
        for (const auto& text : config::current().keys(registry)) {
            auto key = signing::parse_public_key(text);
            if (!key) {
                return std::unexpected(std::move(key).error().with_context(
                    std::format("`registries.{}.keys`", config::registry_name(registry))));
            }
            keys.push_back(*key);
        }
        return Index::open(url, registry, config::token_source(registry), std::move(keys)).transform([&](Index index) {
            if (options_.staging && options_.staging->url == url) {
                index.stage(options_.staging->packages);
            }
            index.choose_revisions(choose(index.source_id()));
            return &indexes_.emplace(url, std::move(index)).first->second;
        });
    });
}

Result<std::string> Provider::source_id(const Dependency& dep) {
    switch (dep.kind) {
    case Dependency::Kind::Registry:
        return index_for(dep.registry.registry).transform([](const Index* index) { return index->source_id(); });
    case Dependency::Kind::Git: return dep.git.source_id();
    case Dependency::Kind::Path:
        // Relative to the root manifest, so the lockfile does not depend on where the project lives.
        return fs::relative(dep.path.path, root_.root).transform([](const std::filesystem::path& p) {
            return "path+" + p.generic_string();
        });
    case Dependency::Kind::System:
    case Dependency::Kind::Vcpkg:
    case Dependency::Kind::Conan:
    case Dependency::Kind::Xmake: break;
    }
    return fail("internal error: the external dependency `{}` ({}) given to the solver", dep.name,
                external_source_id(dep));
}

Result<PackageId> Provider::declare(const Dependency& declared, PackageId by) {
    if (declared.name == root_.name) {
        return fail("package `{}` depends on itself (required by `{}`)", declared.name, packages_[by].name);
    }
    // `[patch.<name>] path/git` replaces the source wherever the name is declared,
    // without making it a dependency of the root. Requirements keep their ranges (require()).
    std::optional<Dependency> replaced;
    const auto patch_spec = root_.patches.find(declared.name);
    const bool patched_source = patch_spec != root_.patches.end() && patch_spec->second.source.has_value();
    if (patched_source) {
        replaced = declared;
        replaced->kind = patch_spec->second.source->kind;
        replaced->git = patch_spec->second.source->git;
        replaced->path = patch_spec->second.source->path;
        replaced->provided_version = patch_spec->second.source->provided_version;
    }
    // The root's Conan or xmake package with an exact version: one candidate, no dependencies.
    // Requirements keep their ranges (require()), so the version must still fit them.
    if (const auto override_it = external_overrides_.find(declared.name);
        override_it != external_overrides_.end() && !patched_source && by != kRoot) {
        const PackageId id = intern(declared.name);
        Package& pkg = packages_[id];
        if (!pkg.declaration) {
            pkg.declaration = override_it->second.first;
            pkg.source = external_source_id(override_it->second.first);
            pkg.declared_by = kRoot;
            pkg.root_override = true;
            pkg.external_override = true;
            pkg.located = true;
            pkg.single_version = override_it->second.second;
        }
        return id;
    }
    const Dependency& dep = replaced ? *replaced : declared;
    return source_id(dep).and_then([&](std::string source) -> Result<PackageId> {
        const PackageId id = intern(dep.name);
        Package& pkg = packages_[id];
        // One name, one source: a locked package never silently moves to another
        // registry or repository (dependency confusion). Without --locked, cx.lock is
        // updated and the change is reported.
        if (const auto* locked_entry = lock_.find(dep.name);
            !pkg.declaration && options_.locked && locked_entry != nullptr && locked_entry->source != source) {
            return fail_kind(
                ErrorKind::Locked,
                "`{}` is locked from `{}`, but `{}` now takes it from `{}`; with --locked, cx won't switch a "
                "package's source. If the change is intended, run without --locked to update cx.lock",
                dep.name, locked_entry->source, packages_[by].name, source);
        }
        if (!pkg.declaration) {
            pkg.declaration = dep;
            pkg.source = source;
            pkg.declared_by = by;
            pkg.root_override = patched_source || (by == kRoot && dep.kind != Dependency::Kind::Registry);
            if (dep.kind == Dependency::Kind::Registry) {
                auto index = index_for(dep.registry.registry);
                if (!index) {
                    return forward_error(index);
                }
                pkg.index = *index;
            }
        } else if (pkg.source != source && !pkg.root_override) {
            return fail("conflicting sources for dependency `{}`:\n  {} (required by `{}`)\n  {} (required by `{}`)",
                        dep.name, describe_source(*pkg.declaration, pkg.source), packages_[pkg.declared_by].name,
                        describe_source(dep, source), packages_[by].name);
        }
        // Pre-releases are only considered when the root manifest asks for one.
        if (by == kRoot && dep.kind == Dependency::Kind::Registry &&
            dep.registry.requirement.find('-') != std::string::npos) {
            pkg.allow_prerelease = true;
        }
        return id;
    });
}

const LockedPackage* Provider::locked(const Package& pkg) const { return locked(pkg.name, pkg.source); }

const LockedPackage* Provider::locked(const std::string& name, const std::string& source) const {
    if (options_.update || std::ranges::contains(options_.update_packages, name)) {
        return nullptr;
    }
    return lock_.find(name, source);
}

const IndexVersion& Provider::choose_revision(const std::string& name, const std::string& source,
                                              std::span<const IndexVersion> revisions) const {
    const auto version = revisions.front().version.to_string();
    const auto revision_of = [&](const LockedPackage& entry) -> const IndexVersion* {
        if (entry.name != name || entry.source != source || entry.version != version) {
            return nullptr;
        }
        const auto it = std::ranges::find(revisions, entry.revision, &IndexVersion::revision);
        return it == revisions.end() ? nullptr : &*it;
    };
    if (const auto* lock = locked(name, source)) {
        if (const auto* kept = revision_of(*lock)) {
            return *kept;
        }
        for (const auto& other : options_.lock_alternatives) {
            if (const auto* kept = revision_of(other)) {
                return *kept;
            }
        }
    }
    if (dates_.active()) {
        // A repair is as new as a release: until it is old enough, the revision before it stays in use.
        const auto* before = previous_.find(name, source);
        const auto* kept = before != nullptr ? revision_of(*before) : nullptr;
        for (const auto& v : revisions | std::views::reverse) {
            if (!v.yanked && !dates_.excludes(v.published, &v == kept)) {
                return v;
            }
        }
    }
    return current_revision(revisions);
}

Result<void> Provider::locate(PackageId package) {
    Package& pkg = packages_[package];
    if (pkg.located) {
        return {};
    }
    const Dependency& dep = *pkg.declaration;
    const auto required_by = packages_[pkg.declared_by].name;

    Result<std::filesystem::path> dir = [&]() -> Result<std::filesystem::path> {
        if (dep.kind == Dependency::Kind::Path) {
            if (!fs::is_directory(dep.path.path)) {
                return fail("path dependency `{}` does not exist: `{}` (required by `{}`)", dep.name,
                            dep.path.path.string(), required_by);
            }
            return dep.path.path;
        }
        const auto* lock = locked(pkg);
        if (const auto vendor_dir = config::current().vendor_dir()) {
            // Vendored: the locked commit's tree, never the network.
            if (lock == nullptr || !lock->commit) {
                return fail("git dependency `{}` is not vendored at a locked commit; run `cx vendor` again (with "
                            "vendored sources, cx can't resolve or update git dependencies)",
                            dep.name);
            }
            pkg.commit = *lock->commit;
            auto vendored = vendor::git_dir(*vendor_dir, dep.name, *lock->commit);
            return vendor::verify(vendored).transform([&] { return std::move(vendored); });
        }
        auto commit = lock != nullptr && lock->commit ? Result<std::string>{*lock->commit}
                                                      : git::resolve(dep.name, dep.git);
        return std::move(commit).and_then([&](const std::string& c) {
            pkg.commit = c;
            return git::checkout(dep.name, dep.git, c);
        });
    }();
    if (!dir) {
        return forward_error(dir);
    }
    pkg.dir = std::move(*dir);

    if (fs::exists(pkg.dir / kManifestName)) {
        auto manifest = load_manifest(pkg.dir);
        if (!manifest) {
            return forward_error(manifest);
        }
        if (manifest->name != dep.name) {
            return fail("dependency `{}` points at package `{}`; the dependency name must match the package name",
                        dep.name, manifest->name);
        }
        if (dep.provided_version) {
            return fail("dependency `{}` sets `version`, but its source has a cx.toml, which already declares "
                        "version {}; remove `version`",
                        dep.name, manifest->version);
        }
        auto version = Version::parse(manifest->version);
        if (!version) {
            return forward_error(version);
        }
        pkg.single_version = std::move(*version);
        pkg.manifest = std::move(*manifest);
    } else {
        auto build_system = foreign::detect(pkg.dir, dep.build_system, dep.name);
        if (!build_system) {
            return forward_error(build_system);
        }
        pkg.build_system = *build_system;
        pkg.single_version = dep.provided_version.value_or(Version{});
    }
    pkg.located = true;
    return {};
}

// --- metadata ---------------------------------------------------------------

Result<const std::vector<IndexVersion>*> Provider::index_versions(PackageId package) {
    const Package& pkg = packages_[package];
    // Locked packages are answered from the disk cache: a fully locked build needs no network.
    const auto* lock = locked(pkg);
    Index* index = pkg.index;
    const std::string name = pkg.name;
    return index->versions(name, lock != nullptr)
        .and_then([&](const std::vector<IndexVersion>* list) -> Result<const std::vector<IndexVersion>*> {
            const bool has_locked = lock == nullptr || std::ranges::any_of(*list, [&](const IndexVersion& v) {
                                        return v.version.to_string() == lock->version && v.revision == lock->revision;
                                    });
            return has_locked ? Result<const std::vector<IndexVersion>*>{list} : index->refresh(name);
        })
        .transform([&](const std::vector<IndexVersion>* list) {
            packages_[package].missing_from_registry = list->empty();
            return list;
        });
}

Result<const IndexVersion*> Provider::index_entry(PackageId package, const Version& version) {
    return index_versions(package).and_then([&](const std::vector<IndexVersion>* list) -> Result<const IndexVersion*> {
        auto it = std::ranges::find(*list, version, &IndexVersion::version);
        if (it == list->end()) {
            return fail("`{}` {} is not in the registry at `{}`", packages_[package].name, version,
                        packages_[package].index->url());
        }
        return &*it;
    });
}

Result<Provider::Meta> Provider::meta(PackageId package, const Version& version) {
    const auto key = version.to_string();
    if (auto it = packages_[package].meta_cache.find(key); it != packages_[package].meta_cache.end()) {
        return it->second;
    }
    auto computed = [&]() -> Result<Meta> {
        if (package == kRoot) {
            return Meta{root_.dependencies, root_.dev_dependencies, root_.features, true, root_.build_dependencies};
        }
        if (packages_[package].declaration->kind != Dependency::Kind::Registry) {
            return locate(package).transform([&] {
                const Package& located = packages_[package];
                if (!located.manifest) {
                    return Meta{{}, {}, {}, false, {}}; // a plain CMake project: dependencies unknown to cx
                }
                return Meta{located.manifest->dependencies, {}, located.manifest->features, true,
                            located.manifest->build_dependencies};
            });
        }
        return index_entry(package, version).and_then([&](const IndexVersion* entry) -> Result<Meta> {
            Meta m;
            m.has_features = entry->cx_package;
            if (entry->cx_package) {
                m.features = entry->features;
            }
            const auto registry = packages_[package].declaration->registry.registry;
            for (const auto& d : entry->dependencies) {
                auto dep = from_index(d, registry);
                if (!dep) {
                    return fail("`{}` {} in the registry: dependency `{}`: {}", packages_[package].name, version,
                                d.name, dep.error().message());
                }
                (d.build ? m.build_dependencies : m.dependencies).push_back(std::move(*dep));
            }
            return m;
        });
    }();
    if (computed) {
        packages_[package].meta_cache.emplace(key, *computed);
    }
    return computed;
}

Result<bool> Provider::has_default_feature(PackageId package) {
    if (packages_[package].declaration->kind != Dependency::Kind::Registry) {
        return locate(package).transform([&] {
            const auto& m = packages_[package].manifest;
            return m && m->features.contains("default");
        });
    }
    return index_versions(package).transform([](const std::vector<IndexVersion>* list) {
        return std::ranges::any_of(
            *list, [](const IndexVersion& v) { return v.cx_package && v.features.contains("default"); });
    });
}

// --- solver interface -------------------------------------------------------

Result<std::vector<Version>> Provider::base_versions(PackageId package) {
    if (!packages_[package].declaration) {
        return fail("internal error: `{}` has no declaration", packages_[package].name);
    }
    if (packages_[package].declaration->kind != Dependency::Kind::Registry) {
        return locate(package).transform([&] { return std::vector<Version>{packages_[package].single_version}; });
    }
    return index_versions(package).transform([&](const std::vector<IndexVersion>* list) {
        const Package& p = packages_[package];
        std::vector<Version> out;
        const bool deny = root_.resolver.incompatible_standards == ResolverSpec::Standards::Deny;
        const bool deny_cx = root_.resolver.incompatible_cx_versions == ResolverSpec::Policy::Deny;
        for (auto it = list->rbegin(); it != list->rend(); ++it) {
            const bool is_locked = pinned(p, it->version);
            if ((it->yanked || (it->version.is_prerelease() && !p.allow_prerelease)) && !is_locked) {
                continue;
            }
            if (deny && !is_locked && too_new(it->language, it->public_standard())) {
                packages_[package].standard_filtered = true;
                continue;
            }
            // A version that needs a newer cx can't be built even when locked.
            if (deny_cx && needs_newer_cx(*it)) {
                packages_[package].cx_version_filtered = true;
                continue;
            }
            if (dates_.active() && !is_locked) {
                if (!it->published) {
                    packages_[package].undated = packages_[package].undated || dates_.exclude_newer.has_value();
                } else {
                    // What cx.lock already has stays, even for `cx update`: a cooldown only delays upgrades.
                    const auto* before = previous_.find(p.name, p.source);
                    const bool kept = before != nullptr && before->version == it->version.to_string() &&
                                      before->revision == it->revision;
                    if (auto why = dates_.excludes(it->published, kept)) {
                        if (!packages_[package].date_excluded) {
                            const auto hint = why->contains("exclude-newer")
                                                  ? std::string{"so are the versions published after it"}
                                                  : std::format("newer versions wait until they are old enough "
                                                                "(`cx update {} --cooldown 0` takes them now)",
                                                                p.name);
                            packages_[package].date_excluded =
                                std::format("`{}` {} is excluded ({}); {}", p.name, it->version, *why, hint);
                        }
                        continue;
                    }
                }
            }
            out.push_back(it->version);
        }
        return out;
    });
}

Result<std::vector<Version>> Provider::versions(PackageId package) {
    if (!packages_[package].base) {
        return base_versions(package);
    }
    // A feature package has the versions of its base that define the feature.
    const PackageId base = *packages_[package].base;
    const std::string feature = packages_[package].feature;
    return base_versions(base).and_then([&](const std::vector<Version>& all) -> Result<std::vector<Version>> {
        std::vector<Version> out;
        for (const auto& v : all) {
            auto m = meta(base, v);
            if (!m) {
                return forward_error(m);
            }
            if (m->defines(feature)) {
                out.push_back(v);
            }
        }
        return out;
    });
}

void Provider::prefetch(const std::vector<PackageId>& packages) {
    std::map<Index*, std::vector<std::pair<std::string, bool>>> by_index;
    for (const PackageId id : packages) {
        const Package& pkg = packages_[packages_[id].base.value_or(id)];
        if (pkg.index != nullptr) {
            by_index[pkg.index].emplace_back(pkg.name, locked(pkg) != nullptr);
        }
    }
    for (auto& [index, names] : by_index) {
        index->prefetch(names);
    }
}

void Provider::lookahead(const std::vector<PackageId>& ids, const std::vector<const Dependency*>& deps) {
    // The solver will most likely pick the locked or newest matching version of each
    // dependency; fetch the index files *its* dependencies need now, in one batch.
    // This only warms the index cache: nothing is declared, so a version that ends up
    // not being chosen cannot affect the resolution.
    std::map<Index*, std::vector<std::pair<std::string, bool>>> next;
    for (std::size_t i = 0; i < ids.size(); ++i) {
        const Package& pkg = packages_[ids[i]];
        if (pkg.index == nullptr) {
            continue;
        }
        auto list = pkg.index->versions(pkg.name, locked(pkg) != nullptr);
        if (!list || (*list)->empty()) {
            continue; // reported when the solver gets there
        }
        const auto* lock = locked(pkg);
        const IndexVersion* likely = nullptr;
        for (auto it = (*list)->rbegin(); it != (*list)->rend(); ++it) {
            if (lock != nullptr && it->version.to_string() == lock->version) {
                likely = &*it;
                break;
            }
            if (likely == nullptr && !it->yanked && !it->version.is_prerelease() &&
                range_of(*deps[i]).contains(it->version)) {
                likely = &*it;
            }
        }
        if (likely == nullptr) {
            continue;
        }
        for (const auto& dep : likely->dependencies) {
            if (!dep.optional) {
                const auto* dep_lock = lock_.find(dep.name, pkg.index->source_id());
                next[pkg.index].emplace_back(dep.name, dep_lock != nullptr && !options_.update);
            }
        }
    }
    for (auto& [index, names] : next) {
        index->prefetch(names);
    }
}

Result<void> Provider::require(std::vector<Requirement>& out, const std::vector<const Dependency*>& deps,
                               PackageId by) {
    // Declare everything first, so the index files can be fetched in parallel before
    // has_default_feature() needs them.
    std::vector<PackageId> ids;
    for (const auto* dep : deps) {
        auto id = declare(*dep, by);
        if (!id) {
            return forward_error(id);
        }
        ids.push_back(*id);
    }
    prefetch(ids);
    lookahead(ids, deps);
    for (std::size_t i = 0; i < deps.size(); ++i) {
        const Dependency& dep = *deps[i];
        const auto range = range_of(dep);
        const auto origin = origin_of(dep);
        out.push_back({ids[i], range, std::nullopt, origin});
        for (const auto& feature : dep.features) {
            out.push_back({feature_package(ids[i], feature), range, std::nullopt, origin});
        }
        if (dep.default_features) {
            auto has_default = has_default_feature(ids[i]);
            if (!has_default) {
                return forward_error(has_default);
            }
            if (*has_default) {
                out.push_back({feature_package(ids[i], "default"), range, std::nullopt, origin});
            }
        }
    }
    return {};
}

Result<std::vector<Requirement>> Provider::compute_dependencies(PackageId package, const Version& version) {
    std::vector<Requirement> out;
    const auto solvable = [](const Dependency& d) { return !d.is_external(); };

    if (package == kRoot) {
        // The root is solved with every feature on, so the lockfile covers all of them.
        std::vector<const Dependency*> deps;
        for (const auto* list : {&root_.dependencies, &root_.dev_dependencies, &root_.build_dependencies}) {
            for (const auto& d : *list) {
                if (solvable(d)) {
                    deps.push_back(&d);
                }
            }
        }
        if (auto required = require(out, deps, kRoot); !required) {
            return forward_error(required);
        }
        // A workspace's members are solved with all of their features on, as a single
        // package's root is, so cx.lock doesn't depend on which member is built.
        if (root_.is_workspace_resolution()) {
            for (const auto& member : root_.dependencies) {
                const PackageId id = intern(member.name);
                if (auto located = locate(id); !located) {
                    return forward_error(located);
                }
                const auto& m = packages_[id].manifest;
                if (!m) {
                    continue;
                }
                for (const auto& [feature, _] : m->features) {
                    out.push_back({feature_package(id, feature), VersionSet::full()});
                }
                for (const auto& dep : m->dependencies) {
                    if (dep.optional) {
                        out.push_back({feature_package(id, dep.name), VersionSet::full()});
                    }
                }
            }
        }
        const Meta root_meta{root_.dependencies, {}, {}, true, {}};
        for (const auto& [feature, items] : root_.features) {
            for (const auto& item : items) {
                const auto parsed = split_item(item);
                const auto* dep = root_meta.find(parsed.name);
                // CMake options don't affect versions, so they never reach the solver.
                if (parsed.dep_feature && !parsed.is_cmake_option() && dep != nullptr && solvable(*dep)) {
                    const PackageId id = intern(dep->name);
                    out.push_back({feature_package(id, *parsed.dep_feature), range_of(*dep),
                                   parsed.weak ? std::optional{id} : std::nullopt, origin_of(*dep)});
                }
            }
        }
        return out;
    }

    if (!packages_[package].base) {
        auto m = meta(package, version);
        if (!m) {
            return forward_error(m);
        }
        std::vector<const Dependency*> deps;
        for (const auto& d : m->dependencies) {
            if (solvable(d) && !d.optional) {
                deps.push_back(&d);
            }
        }
        for (const auto& d : m->build_dependencies) {
            deps.push_back(&d); // one version per package, whether it's linked or run
        }
        if (auto required = require(out, deps, package); !required) {
            return forward_error(required);
        }
        return out;
    }

    // A feature package: its base at exactly this version, plus what the feature enables.
    const PackageId base = *packages_[package].base;
    const std::string feature = packages_[package].feature;
    out.push_back({base, VersionSet::exact(version)});
    auto m = meta(base, version);
    if (!m) {
        return forward_error(m);
    }
    for (const auto& item : m->items(feature)) {
        const auto parsed = split_item(item);
        const auto* dep = m->find(parsed.name);
        if (!parsed.explicit_dep && !parsed.dep_feature && (dep == nullptr || !dep->optional)) {
            out.push_back({feature_package(base, parsed.name), VersionSet::exact(version)}); // another feature
            continue;
        }
        if (dep == nullptr) {
            return fail("`{}` {}: feature `{}` refers to unknown dependency `{}`", packages_[base].name, version,
                        feature, parsed.name);
        }
        if (!solvable(*dep)) {
            continue; // system dependencies are checked by CMake
        }
        if (parsed.weak) {
            // "dep?/f": if dep is selected anyway, it must have f; dep itself is not required.
            if (!parsed.is_cmake_option()) {
                if (auto declared = declare(*dep, base); !declared) {
                    return forward_error(declared);
                }
                const PackageId id = intern(parsed.name);
                out.push_back({feature_package(id, *parsed.dep_feature), range_of(*dep), id, origin_of(*dep)});
            }
            continue;
        }
        if (auto required = require(out, {dep}, base); !required) {
            return forward_error(required);
        }
        if (parsed.dep_feature && !parsed.is_cmake_option()) {
            out.push_back({feature_package(intern(parsed.name), *parsed.dep_feature), range_of(*dep), std::nullopt,
                           origin_of(*dep)});
        }
    }
    return out;
}

Result<std::vector<Requirement>> Provider::dependencies(PackageId package, const Version& version) {
    const auto key = version.to_string();
    if (auto it = packages_[package].dependency_cache.find(key); it != packages_[package].dependency_cache.end()) {
        return it->second;
    }
    return compute_dependencies(package, version).transform([&](std::vector<Requirement> reqs) {
        packages_[package].dependency_cache.emplace(key, reqs);
        return reqs;
    });
}

std::vector<Version> Provider::preferred(PackageId package) {
    std::vector<Version> out;
    if (package == kRoot) {
        return out;
    }
    const Package& pkg = packages_[packages_[package].base.value_or(package)];
    const auto* lock = pkg.declaration ? locked(pkg) : nullptr;
    if (lock == nullptr) {
        return out;
    }
    if (auto version = Version::parse(lock->version)) {
        out.push_back(*version);
    }
    // After a lockfile merge, the other side's version is the next best choice.
    for (const auto& other : options_.lock_alternatives) {
        if (other.name == pkg.name && other.source == pkg.source) {
            if (auto version = Version::parse(other.version)) {
                out.push_back(*version);
            }
        }
    }
    return out;
}

std::vector<std::string> Provider::undated() const {
    std::vector<std::string> out;
    for (const auto& pkg : packages_) {
        if (pkg.undated) {
            out.push_back(pkg.name);
        }
    }
    std::ranges::sort(out);
    return out;
}

bool Provider::pinned(const Package& pkg, const Version& version) const {
    const auto* lock = locked(pkg);
    if (lock == nullptr) {
        return false;
    }
    const auto text = version.to_string();
    return lock->version == text || std::ranges::any_of(options_.lock_alternatives, [&](const LockedPackage& other) {
               return other.name == pkg.name && other.source == pkg.source && other.version == text;
           });
}

bool Provider::too_new(std::optional<std::string_view> language, std::optional<int> standard) const {
    if (root_.resolver.incompatible_standards == ResolverSpec::Standards::Allow || !language || !standard ||
        *language != to_string(root_.language)) {
        return false; // older index entries don't say; other languages don't propagate
    }
    const int ceiling = root_.resolver.max_standard.value_or(root_.standard);
    return standard_year(root_.language, *standard) > standard_year(root_.language, ceiling);
}

std::string Provider::ceiling_name() const {
    return std::format("{}{}", root_.language == Language::Cxx ? "C++" : "C",
                       root_.resolver.max_standard.value_or(root_.standard));
}

bool Provider::needs_newer_cx(const IndexVersion& version) const {
    if (root_.resolver.incompatible_cx_versions == ResolverSpec::Policy::Allow || !version.cx_version) {
        return false;
    }
    auto required = parse_cx_version(*version.cx_version);
    return required && *required > running_cx_version();
}

std::optional<Version> Provider::choose(PackageId package, const std::vector<Version>& allowed) {
    const bool standards = root_.resolver.incompatible_standards == ResolverSpec::Policy::Fallback;
    const bool cx_versions = root_.resolver.incompatible_cx_versions == ResolverSpec::Policy::Fallback;
    if ((!standards && !cx_versions) || package == kRoot || packages_[package].base ||
        !packages_[package].declaration || packages_[package].declaration->kind != Dependency::Kind::Registry) {
        return std::nullopt;
    }
    // `fallback`: the first allowed version whose standard and cx version fit; if none does, the
    // first one that fits the cx version (it can't be built otherwise), else the solver's usual choice.
    auto list = index_versions(package);
    if (!list) {
        return std::nullopt;
    }
    std::optional<Version> buildable;
    for (const auto& v : allowed) {
        const auto entry = std::ranges::find(**list, v, &IndexVersion::version);
        if (entry == (*list)->end()) {
            continue;
        }
        const bool cx_fits = !cx_versions || !needs_newer_cx(*entry);
        if (cx_fits && (!standards || !too_new(entry->language, entry->public_standard()))) {
            return v;
        }
        if (cx_fits && !buildable) {
            buildable = v;
        }
    }
    return buildable;
}

std::optional<std::string> Provider::note(PackageId package) const {
    if (package == kRoot) {
        return std::nullopt;
    }
    if (const auto base = packages_[package].base) {
        const Package& b = packages_[*base];
        if (b.external_override) {
            return std::format("`{}` comes from the root's `{}`, which has no cx features", b.name,
                               external_source_id(*b.declaration));
        }
        if (b.located && !b.manifest) {
            return std::format("`{}` is a plain CMake project, so it has no features", b.name);
        }
        return std::format("`{}` only has the versions of `{}` that define the feature `{}`",
                           packages_[package].name, b.name, packages_[package].feature);
    }
    const Package& pkg = packages_[package];
    if (!pkg.declaration) {
        return std::nullopt;
    }
    const auto& dep = *pkg.declaration;
    if (pkg.external_override) {
        return std::format("`{}` comes from the root's `{}`, which overrides every other declaration of `{}`, so its "
                           "only candidate is version {}",
                           pkg.name, external_source_id(dep), pkg.name, pkg.single_version);
    }
    if (dep.kind == Dependency::Kind::Registry) {
        if (pkg.missing_from_registry) {
            if (pkg.index->vendored()) {
                return std::format("`{}` is not in the vendored sources; run `cx vendor` again", pkg.name);
            }
            return std::format("`{}` is not in the registry at `{}`", pkg.name, pkg.index->url());
        }
        if (pkg.date_excluded) {
            return *pkg.date_excluded;
        }
        if (pkg.cx_version_filtered) {
            return std::format("versions of `{}` that need a newer cx than {} are left out "
                               "(`resolver.incompatible-cx-versions = \"deny\"`); update cx with `cx self update`",
                               pkg.name, running_cx_version());
        }
        if (pkg.standard_filtered) {
            return std::format("versions of `{}` that need a newer standard than {} are left out "
                               "(`resolver.incompatible-standards = \"deny\"`); raise `package.standard` or "
                               "`resolver.max-standard`",
                               pkg.name, ceiling_name());
        }
        return std::nullopt;
    }
    if (!pkg.located) {
        return std::nullopt;
    }
    const auto origin = dep.kind == Dependency::Kind::Git ? std::format("git repository `{}`", dep.git.url)
                                                          : std::format("path `{}`", dep.path.path.string());
    const auto version = pkg.manifest ? std::format("version {} (from its cx.toml)", pkg.single_version)
                                      : std::format("version {} (set `version` in the dependency to change it)",
                                                    pkg.single_version);
    return std::format("`{}` comes from the {}{}, so its only candidate is {}", pkg.name, origin,
                       pkg.root_override ? ", which overrides the registry" : "", version);
}

// --- after solving ----------------------------------------------------------

Result<Resolution> Provider::materialize(const solver::Solution& solution) {
    // Selected (base) packages by name.
    std::map<std::string, std::pair<PackageId, Version>> selected;
    for (const auto& [id, version] : solution.versions) {
        if (id != kRoot && !packages_[id].base) {
            selected.emplace(packages_[id].name, std::pair{id, version});
        }
    }

    // --- feature pass: which packages and features does this build use? ---
    std::set<std::string> active;
    std::map<std::string, std::set<std::string>> enabled;
    std::map<std::string, std::set<std::string>> edges;
    std::map<std::string, std::set<std::string>> build_edges; // build-dependencies: run, never linked
    std::map<std::string, std::pair<Dependency, std::string>> systems; // name -> declaration, required by

    const auto meta_of = [&](const std::string& name) -> Result<Meta> {
        if (name == root_.name) {
            return meta(kRoot, Version{});
        }
        auto it = selected.find(name);
        if (it == selected.end()) {
            return fail("internal error: `{}` is needed but was not selected by the solver", name);
        }
        return meta(it->second.first, it->second.second);
    };

    std::function<Result<void>(const std::string&, const Dependency&)> activate_dep;
    std::function<Result<void>(const std::string&)> activate_package;
    std::function<Result<void>(const std::string&, const std::string&)> activate_feature;
    // "dep?/f" items waiting for `parent` to enable `dep`: (parent, dep) -> items.
    // Each item is (feature, what it enables of dep).
    std::map<std::pair<std::string, std::string>, std::vector<std::pair<std::string, std::string>>> weak_pending;
    // CMake options set by features: dep -> KEY -> (VALUE, the feature that set it).
    std::map<std::string, std::map<std::string, std::pair<std::string, std::string>>> cmake_options;

    // Applies "dep/f" or "dep/KEY=VALUE" once `dep` is active.
    const auto apply_dep_item = [&](const std::string& parent, const std::string& feature, const std::string& dep,
                                    const std::string& item) -> Result<void> {
        const auto eq = item.find('=');
        if (eq == std::string::npos) {
            return activate_feature(dep, item);
        }
        const auto key = item.substr(0, eq);
        const auto value = item.substr(eq + 1);
        const auto origin = std::format("{}/{}", parent, feature);
        auto [it, inserted] = cmake_options[dep].try_emplace(key, value, origin);
        if (!inserted && it->second.first != value) {
            return fail("the features `{}` and `{}` set the CMake option `{}` of `{}` to different values (`{}` and "
                        "`{}`)",
                        it->second.second, origin, key, dep, it->second.first, value);
        }
        return {};
    };

    // Platform-specific dependencies were solved for every platform; this
    // build only uses those whose condition holds for its platform.
    const auto platform = options_.platform ? cfg::from_triple(*options_.platform) : cfg::host();
    const auto for_this_platform = [&](const Dependency& dep) {
        return options_.all_platforms || !dep.platform || cfg::applies(*dep.platform, platform);
    };

    activate_dep = [&](const std::string& parent, const Dependency& dep) -> Result<void> {
        if (!for_this_platform(dep)) {
            return {};
        }
        // A declaration the root's Conan or xmake package stands in for becomes that package.
        if (!dep.is_external() && is_external_override(dep.name)) {
            Dependency replaced = *packages_[intern(dep.name)].declaration;
            replaced.platform = dep.platform;
            return activate_dep(parent, replaced);
        }
        const bool first_edge = edges[parent].insert(dep.name).second;
        if (dep.is_external()) {
            // "system+ZLIB" or "vcpkg+zlib": two declarations of a name must agree on it.
            const auto describe = [](const Dependency& d) { return external_source_id(d); };
            auto [it, inserted] = systems.try_emplace(dep.name, dep, parent);
            if (!inserted && describe(it->second.first) != describe(dep)) {
                return fail("conflicting sources for dependency `{}`:\n  {} (required by `{}`)\n  "
                            "{} (required by `{}`)",
                            dep.name, describe(it->second.first), it->second.second, describe(dep), parent);
            }
            if (!it->second.first.links) {
                it->second.first.links = dep.links;
            }
            if (!inserted && (dep.kind == Dependency::Kind::Conan || dep.kind == Dependency::Kind::Xmake)) {
                // One install for everyone, with every option anyone asks for.
                auto& options = it->second.first.options;
                for (const auto& o : dep.options) {
                    if (!std::ranges::contains(options, o)) {
                        options.push_back(o);
                    }
                }
            }
            if (!inserted && dep.kind == Dependency::Kind::Vcpkg) {
                // One vcpkg install for everyone: the port gets every feature anyone asks for.
                auto& features = it->second.first.features;
                for (const auto& f : dep.features) {
                    if (!std::ranges::contains(features, f)) {
                        features.push_back(f);
                    }
                }
                std::ranges::sort(features);
                it->second.first.default_features = it->second.first.default_features || dep.default_features;
            }
            if (selected.contains(dep.name) && !is_external_override(dep.name)) {
                if (dep.kind == Dependency::Kind::Conan || dep.kind == Dependency::Kind::Xmake) {
                    const auto example = dep.kind == Dependency::Kind::Conan
                                             ? std::format("conan = \"{}/<version>\"", dep.conan.reference.name)
                                             : std::format("xmake = \"{} <version>\"", dep.xmake.name);
                    return fail("`{0}` is declared as `{1}` by `{2}`, but other packages take `{0}` from cx's "
                                "sources; to use the {3} package for all of them, declare it in the root's cx.toml "
                                "with an exact version and no platform condition: `{0} = {{ {4} }}`",
                                dep.name, external_source_id(dep), parent,
                                dep.kind == Dependency::Kind::Conan ? "Conan" : "xmake", example);
                }
                return fail("`{}` is declared as `{}` by `{}` but resolved from another source", dep.name,
                            external_source_id(dep), parent);
            }
            return {};
        }
        auto activated = activate_package(dep.name);
        for (const auto& feature : dep.features) {
            activated = std::move(activated).and_then([&] { return activate_feature(dep.name, feature); });
        }
        if (dep.default_features) {
            activated = std::move(activated).and_then([&] { return activate_feature(dep.name, "default"); });
        }
        // Weak items of `parent` that were waiting for this dependency.
        if (first_edge) {
            if (auto it = weak_pending.find({parent, dep.name}); it != weak_pending.end()) {
                const auto items = std::move(it->second);
                weak_pending.erase(it);
                for (const auto& [feature, item] : items) {
                    activated = std::move(activated).and_then(
                        [&] { return apply_dep_item(parent, feature, dep.name, item); });
                }
            }
        }
        return activated;
    };

    // A build-dependency's package (and its default features) is built for its binaries.
    const auto activate_build_dep = [&](const std::string& parent, const Dependency& dep) -> Result<void> {
        if (is_external_override(dep.name)) {
            return fail("`{0}` runs binaries of `{1}` (a build-dependency), but the root's `{2}` replaces `{1}`, and "
                        "Conan and xmake packages have no binaries cx can build; remove one of the two declarations",
                        parent, dep.name, external_source_id(*packages_[intern(dep.name)].declaration));
        }
        build_edges[parent].insert(dep.name);
        auto activated = activate_package(dep.name);
        for (const auto& feature : dep.features) {
            activated = std::move(activated).and_then([&] { return activate_feature(dep.name, feature); });
        }
        if (dep.default_features) {
            activated = std::move(activated).and_then([&] { return activate_feature(dep.name, "default"); });
        }
        return activated;
    };

    activate_package = [&](const std::string& name) -> Result<void> {
        if (!active.insert(name).second) {
            return {};
        }
        return meta_of(name).and_then([&](const Meta& m) -> Result<void> {
            for (const auto& dep : m.dependencies) {
                if (!dep.optional) {
                    if (auto r = activate_dep(name, dep); !r) {
                        return r;
                    }
                }
            }
            for (const auto& dep : m.build_dependencies) {
                if (auto r = activate_build_dep(name, dep); !r) {
                    return r;
                }
            }
            return {};
        });
    };

    activate_feature = [&](const std::string& name, const std::string& feature) -> Result<void> {
        if (!enabled[name].insert(feature).second) {
            return {};
        }
        return meta_of(name).and_then([&](const Meta& m) -> Result<void> {
            if (!m.defines(feature)) {
                return fail("package `{}` has no feature `{}`", name, feature);
            }
            for (const auto& item : m.items(feature)) {
                const auto parsed = split_item(item);
                const auto* dep = m.find(parsed.name);
                Result<void> r;
                if (!parsed.explicit_dep && !parsed.dep_feature && (dep == nullptr || !dep->optional)) {
                    r = activate_feature(name, parsed.name);
                } else if (dep == nullptr) {
                    r = fail("`{}`: feature `{}` refers to unknown dependency `{}`", name, feature, parsed.name);
                } else if (parsed.weak) {
                    // Only if `name` enables the dependency, now or later.
                    if (edges[name].contains(parsed.name)) {
                        r = apply_dep_item(name, feature, parsed.name, *parsed.dep_feature);
                    } else {
                        weak_pending[{name, parsed.name}].emplace_back(feature, *parsed.dep_feature);
                    }
                } else {
                    r = activate_dep(name, *dep);
                    // Not when the dependency isn't used on this platform.
                    if (r && parsed.dep_feature && edges[name].contains(parsed.name)) {
                        r = apply_dep_item(name, feature, parsed.name, *parsed.dep_feature);
                    }
                }
                if (!r) {
                    return r;
                }
            }
            return {};
        });
    };

    // The root: its regular and dev dependencies, then the requested features.
    active.insert(root_.name);
    std::vector<std::string> root_regular;
    std::vector<std::string> root_dev;
    for (const auto& dep : root_.dependencies) {
        if (!dep.optional && for_this_platform(dep)) {
            root_regular.push_back(dep.name);
            if (auto r = activate_dep(root_.name, dep); !r) {
                return forward_error(r);
            }
        }
    }
    for (const auto& dep : root_.build_dependencies) {
        if (auto r = activate_build_dep(root_.name, dep); !r) {
            return forward_error(r);
        }
    }
    for (const auto& dep : root_.dev_dependencies) {
        if (!for_this_platform(dep)) {
            continue;
        }
        root_dev.push_back(dep.name);
        if (auto r = activate_dep(root_.name, dep); !r) {
            return forward_error(r);
        }
    }
    const Meta root_meta{root_.dependencies, {}, root_.features, true, {}};
    std::vector<std::string> requested = options_.features.features;
    if (options_.features.all_features) {
        for (const auto& [feature, _] : root_.features) {
            requested.push_back(feature);
        }
        for (const auto& dep : root_.dependencies) {
            if (dep.optional) {
                requested.push_back(dep.name);
            }
        }
    }
    if (!options_.features.no_default_features) {
        requested.emplace_back("default");
    }
    for (const auto& feature : requested) {
        if (!root_meta.defines(feature)) {
            std::string available;
            for (const auto& [f, _] : root_.features) {
                available += (available.empty() ? "" : ", ") + f;
            }
            for (const auto& dep : root_.dependencies) {
                if (dep.optional) {
                    available += (available.empty() ? "" : ", ") + dep.name;
                }
            }
            return fail("package `{}` has no feature `{}`{}", root_.name, feature,
                        available.empty() ? std::string{" (it defines none)"}
                                          : std::format(" (available: {})", available));
        }
        if (auto r = activate_feature(root_.name, feature); !r) {
            return forward_error(r);
        }
    }
    // Optional root dependencies enabled by features count as regular dependencies.
    for (const auto& dep : root_.dependencies) {
        if (dep.optional && edges[root_.name].contains(dep.name)) {
            root_regular.push_back(dep.name);
        }
    }

    // A freestanding build: what the index knows to be hosted-only is refused before it is downloaded.
    // (Entries that don't say, and other sources, are checked once their cx.toml is here.)
    if (options_.check_freestanding && !options_.all_platforms && firmware::is_freestanding(root_, platform)) {
        std::set<std::string> linked{root_.name}; // not build-dependencies: those run on the host
        std::deque<std::string> queue{root_.name};
        while (!queue.empty()) {
            const auto parent = std::move(queue.front());
            queue.pop_front();
            for (const auto& name : edges[parent]) {
                auto it = selected.find(name);
                if (it == selected.end() || !linked.insert(name).second) {
                    continue;
                }
                queue.push_back(name);
                const auto& package = packages_[it->second.first];
                if (package.external_override || package.declaration->kind != Dependency::Kind::Registry) {
                    continue;
                }
                auto entry = index_entry(it->second.first, it->second.second);
                if (!entry) {
                    return forward_error(entry);
                }
                if ((*entry)->freestanding == false) {
                    return fail("this build is freestanding (`freestanding = true` in `[target.<...>.build]`), but "
                                "`{} {}`, which `{}` depends on, needs a hosted C or C++ library, its registry entry "
                                "says; use another version or package, or make the dependency platform-specific",
                                name, it->second.second, parent);
                }
            }
        }
    }

    // --- fetch the active registry packages, in parallel per registry ---
    std::map<Index*, std::vector<ArchiveRequest>> downloads;
    for (const auto& name : active) {
        auto it = selected.find(name);
        if (it == selected.end() || packages_[it->second.first].declaration->kind != Dependency::Kind::Registry) {
            continue;
        }
        auto entry = index_entry(it->second.first, it->second.second);
        if (!entry) {
            return forward_error(entry);
        }
        downloads[packages_[it->second.first].index].push_back({name, *entry});
    }
    std::map<std::string, std::filesystem::path> fetched;
    for (auto& [index, requests] : downloads) {
        auto dirs = index->fetch_all(requests);
        if (!dirs) {
            return forward_error(dirs);
        }
        for (std::size_t i = 0; i < requests.size(); ++i) {
            fetched.emplace(requests[i].name, (*dirs)[i]);
        }
    }

    // --- resolved packages and the lockfile ---
    const auto feature_list = [&](const std::string& name, const Meta& m) {
        std::vector<std::string> out;
        for (const auto& f : enabled[name]) {
            if (f != "default" || m.features.contains("default")) {
                out.push_back(f);
            }
        }
        return out;
    };
    std::map<std::string, ResolvedPackage> resolved;
    Lockfile lockfile;
    for (const auto& [name, entry] : selected) {
        const auto& [id, version] = entry;
        if (packages_[id].external_override) {
            continue; // in `systems`, and never in cx.lock
        }
        auto m = meta(id, version);
        if (!m) {
            return forward_error(m);
        }
        const Package& pkg = packages_[id];
        const bool registry = pkg.declaration->kind == Dependency::Kind::Registry;
        const IndexVersion* iv = nullptr;
        if (registry) {
            auto e = index_entry(id, version);
            if (!e) {
                return forward_error(e);
            }
            iv = *e;
        }

        // The lockfile covers every selected package, whether this build uses it or not.
        LockedPackage lock_entry;
        lock_entry.name = name;
        lock_entry.version = version.to_string();
        lock_entry.source = pkg.source;
        lock_entry.commit = pkg.commit;
        if (iv != nullptr) {
            lock_entry.checksum = iv->checksum;
            lock_entry.revision = iv->revision;
        }
        // A changed patch file is a lockfile change, so --locked notices it.
        const auto patch_spec = root_.patches.find(name);
        std::vector<std::string> patch_hashes;
        if (patch_spec != root_.patches.end() && !patch_spec->second.files.empty()) {
            auto hashed = patch::hashes(patch_spec->second);
            if (!hashed) {
                return forward_error(hashed);
            }
            patch_hashes = std::move(*hashed);
        }
        lock_entry.patches = patch_hashes;
        for (const auto* list : {&m->dependencies, &m->build_dependencies}) {
            for (const auto& dep : *list) {
                if (selected.contains(dep.name) && !is_external_override(dep.name) &&
                    !std::ranges::contains(lock_entry.dependencies, dep.name)) {
                    lock_entry.dependencies.push_back(dep.name);
                }
            }
        }
        std::ranges::sort(lock_entry.dependencies);
        lockfile.packages.push_back(std::move(lock_entry));
        if (!active.contains(name)) {
            continue;
        }

        // Say when a dependency needs a newer standard than the root uses.
        {
            std::optional<std::string> language;
            std::optional<int> standard;
            if (iv != nullptr) {
                language = iv->language;
                standard = iv->public_standard();
            } else if (pkg.manifest) {
                language = std::string{to_string(pkg.manifest->language)};
                standard = pkg.manifest->public_standard();
            }
            if (too_new(language, standard)) {
                term::warn(std::format("`{}` {} needs {}{}, but this package uses {}; raise `package.standard`, "
                                       "or pin `{}` to a version that supports {}",
                                       name, version, root_.language == Language::Cxx ? "C++" : "C", *standard,
                                       ceiling_name(), name, ceiling_name()));
            }
        }

        ResolvedPackage rp;
        rp.name = name;
        rp.declaration = *pkg.declaration;
        rp.version = version;
        rp.features = feature_list(name, *m);
        if (registry) {
            const auto dir = fetched.find(name);
            if (dir == fetched.end()) {
                return fail("internal error: `{}` was not fetched", name);
            }
            rp.source_dir = dir->second;
            if (iv->cx_package) {
                auto manifest = load_manifest(rp.source_dir);
                if (!manifest) {
                    return forward_error(manifest);
                }
                // The index has no system or vcpkg dependencies; take them from the package's cx.toml.
                const Meta from_manifest{manifest->dependencies, {}, manifest->features, true, {}};
                for (const auto& dep : manifest->dependencies) {
                    if (!dep.is_external()) {
                        continue;
                    }
                    const bool wanted = !dep.optional || std::ranges::any_of(enabled[name], [&](const auto& f) {
                        const auto items = from_manifest.items(f);
                        return std::ranges::contains(items, "dep:" + dep.name) ||
                               std::ranges::contains(items, dep.name);
                    });
                    if (wanted) {
                        if (auto r = activate_dep(name, dep); !r) {
                            return forward_error(r);
                        }
                    }
                }
                rp.kind = ResolvedPackage::Kind::Native;
                rp.manifest = std::move(*manifest);
            } else {
                if (!fs::exists(rp.source_dir / "CMakeLists.txt")) {
                    return fail("registry package `{}` {} has no CMakeLists.txt", name, version);
                }
                rp.kind = ResolvedPackage::Kind::CMake;
                if (rp.declaration.targets.empty()) {
                    rp.declaration.targets = iv->targets;
                }
                // The index's options first, so the dependent's own `options` win.
                std::vector<std::string> options;
                for (const auto& [key, value] : iv->options) {
                    options.push_back(std::format("{}={}", key, value));
                }
                options.insert(options.end(), rp.declaration.options.begin(), rp.declaration.options.end());
                rp.declaration.options = std::move(options);
            }
        } else {
            rp.source_dir = pkg.dir;
            rp.commit = pkg.commit;
            rp.kind = pkg.manifest ? ResolvedPackage::Kind::Native : foreign::package_kind(pkg.build_system);
            rp.manifest = pkg.manifest;
        }
        if (!patch_hashes.empty()) {
            if (pkg.declaration->kind == Dependency::Kind::Path) {
                return fail("`[patch.{0}] files` can't apply to `{0}`, a path dependency at `{1}`: edit its files "
                            "directly",
                            name, pkg.declaration->path.path.string());
            }
            auto patched = patch::apply({.name = name,
                                         .version = version.to_string(),
                                         .source = rp.source_dir,
                                         .identity = iv != nullptr ? iv->checksum : pkg.commit.value_or(pkg.source),
                                         .spec = patch_spec->second,
                                         .hashes = patch_hashes});
            if (!patched) {
                return forward_error(patched);
            }
            rp.source_dir = std::move(*patched);
            if (rp.manifest) {
                // The same cx.toml (patches can't change it), at the patched copy's place.
                auto manifest = load_manifest(rp.source_dir);
                if (!manifest) {
                    return forward_error(manifest);
                }
                rp.manifest = std::move(*manifest);
            }
        }
        // For `cx sbom`: what the dependent says wins over what the package says.
        rp.license = rp.declaration.license;
        if (!rp.license && rp.manifest) {
            rp.license = rp.manifest->license;
        }
        if (!rp.license && iv != nullptr) {
            rp.license = iv->license;
        }
        rp.links = rp.manifest && rp.manifest->links ? rp.manifest->links : rp.declaration.links;
        if (!rp.links && iv != nullptr) {
            rp.links = iv->links;
        }
        resolved.emplace(name, std::move(rp));
    }
    for (auto& [name, decl] : systems) {
        ResolvedPackage rp;
        rp.name = name;
        switch (decl.first.kind) {
        case Dependency::Kind::Vcpkg: rp.kind = ResolvedPackage::Kind::Vcpkg; break;
        case Dependency::Kind::Conan: rp.kind = ResolvedPackage::Kind::Conan; break;
        case Dependency::Kind::Xmake: rp.kind = ResolvedPackage::Kind::Xmake; break;
        default: rp.kind = ResolvedPackage::Kind::System; break;
        }
        rp.declaration = decl.first;
        rp.license = rp.declaration.license;
        rp.links = rp.declaration.links;
        resolved.emplace(name, std::move(rp));
    }
    // Edges last: activating registry packages' system dependencies may have added some.
    for (auto& [name, rp] : resolved) {
        rp.dependencies.assign(edges[name].begin(), edges[name].end());
        rp.build_dependencies.assign(build_edges[name].begin(), build_edges[name].end());
        const auto options = cmake_options.find(name);
        if (options == cmake_options.end()) {
            continue;
        }
        const auto& [key, setting] = *options->second.begin();
        if (rp.kind == ResolvedPackage::Kind::Native) {
            return fail("the feature `{}` sets `{}/{}={}`, but `{}` is a cx package, which has features instead of "
                        "CMake options; enable one of its features with `{}/<feature>`",
                        setting.second, name, key, setting.first, name, name);
        }
        // Conan and xmake packages take options; system and vcpkg packages none.
        if (rp.kind == ResolvedPackage::Kind::System || rp.kind == ResolvedPackage::Kind::Vcpkg) {
            return fail("the feature `{}` sets `{}/{}={}`, but `{}` is a system or vcpkg package, which has no "
                        "CMake options",
                        setting.second, name, key, setting.first, name);
        }
        for (const auto& [k, v] : options->second) {
            rp.feature_options.push_back(std::format("{}={}", k, v.first));
        }
    }
    for (const auto& [name, options] : cmake_options) {
        if (!resolved.contains(name)) {
            const auto& [key, setting] = *options.begin();
            return fail("the feature `{}` sets `{}/{}={}`, but `{}` is a system or vcpkg package, which has no "
                        "CMake options",
                        setting.second, name, key, setting.first, name);
        }
    }

    // A patch for a name nothing depends on is most likely a typo.
    for (const auto& [name, _] : root_.patches) {
        if (!selected.contains(name)) {
            term::warn(std::format("`[patch.{0}]` was not used: no dependency is named `{0}`", name));
        }
    }

    Resolution res;
    res.root = root_;
    res.root_dependencies = root_regular;
    res.root_dev_dependencies = root_dev;
    res.root_build_dependencies.assign(build_edges[root_.name].begin(), build_edges[root_.name].end());
    res.root_features = feature_list(root_.name, root_meta);
    res.lockfile = std::move(lockfile);

    // Dependency order. CMake cannot link libraries that depend on each other, so
    // cycles are an error here even though the versions themselves were solvable.
    std::set<std::string> done;
    std::vector<std::string> stack;
    std::vector<std::string> order;
    const std::function<Result<void>(const std::string&)> visit = [&](const std::string& name) -> Result<void> {
        if (done.contains(name)) {
            return {};
        }
        if (std::ranges::contains(stack, name)) {
            std::string cycle;
            for (auto it = std::ranges::find(stack, name); it != stack.end(); ++it) {
                cycle += *it + " -> ";
            }
            return fail("dependency cycle detected: {}{}", cycle, name);
        }
        auto it = resolved.find(name);
        if (it == resolved.end()) {
            return fail("internal error: `{}` was not resolved", name);
        }
        stack.push_back(name);
        for (const auto* list : {&it->second.dependencies, &it->second.build_dependencies}) {
            for (const auto& dep : *list) {
                if (auto r = visit(dep); !r) {
                    return r;
                }
            }
        }
        stack.pop_back();
        done.insert(name);
        order.push_back(name);
        return {};
    };
    for (const auto& [name, _] : resolved) {
        if (auto r = visit(name); !r) {
            return forward_error(r);
        }
    }

    // Targets, macros and library files are named after identifiers, where `acme/zlib` and `acme_zlib` meet.
    std::map<std::string, std::string> identifiers{{to_identifier(root_.name), root_.name}};
    for (const auto& name : order) {
        if (const auto pkg = resolved.find(name); pkg != resolved.end() && pkg->second.is_external()) {
            continue; // no targets of its own
        }
        const auto [it, inserted] = identifiers.emplace(to_identifier(name), name);
        if (!inserted && it->second != name) {
            return fail("`{}` and `{}` can't be used in one build: both are `{}` in CMake and in macros", it->second,
                        name, it->first);
        }
    }

    // Packages not reachable from the regular dependencies are only needed for tests.
    std::set<std::string> reachable;
    std::deque<std::string> queue{res.root_dependencies.begin(), res.root_dependencies.end()};
    queue.insert(queue.end(), res.root_build_dependencies.begin(), res.root_build_dependencies.end());
    while (!queue.empty()) {
        auto name = std::move(queue.front());
        queue.pop_front();
        if (!reachable.insert(name).second) {
            continue;
        }
        if (auto it = resolved.find(name); it != resolved.end()) {
            queue.insert(queue.end(), it->second.dependencies.begin(), it->second.dependencies.end());
            queue.insert(queue.end(), it->second.build_dependencies.begin(), it->second.build_dependencies.end());
        }
    }
    for (const auto& name : order) {
        auto node = resolved.extract(name);
        node.mapped().dev_only = !reachable.contains(name);
        res.packages.push_back(std::move(node.mapped()));
    }
    if (options_.check_links) {
        if (auto checked = links::check(res); !checked) {
            return forward_error(checked);
        }
    }
    return res;
}

} // namespace cx::registry

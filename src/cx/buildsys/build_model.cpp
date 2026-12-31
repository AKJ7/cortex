/**
 * @file build_model.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief The build plan both backends lower: layouts, targets, settings with scopes, usage
 *        requirements, generators and artifact-cache identities.
 */
#include "cx/buildsys/build_model.hpp"

#include "cx/buildsys/cmake_gen.hpp"
#include "cx/buildsys/visibility.hpp"
#include "cx/formats/sha256.hpp"
#include "cx/support/fs.hpp"
#include "cx/support/term.hpp"
#include "cx/support/version.hpp"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <format>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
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
            // `[lib] modules` only while their features are on.
            add_optional_module_units(layout, manifest, features);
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

std::vector<std::filesystem::path> generator_inputs(const Manifest& manifest, const std::vector<std::string>& inputs) {
    std::vector<std::filesystem::path> out;
    if (inputs.empty()) {
        return out;
    }
    auto files = fs::list_files(manifest.root, true);
    if (!files) {
        return out;
    }
    for (const auto& file : *files) {
        const auto relative = file.lexically_relative(manifest.root).generic_string();
        if (relative.starts_with("target/") || relative.starts_with(".git/")) {
            continue;
        }
        if (std::ranges::any_of(inputs, [&](const std::string& p) { return fs::glob_match(p, relative); })) {
            out.push_back(file);
        }
    }
    return out;
}

namespace {

/** Where a package's standard comes from: a profile's `standard` (members), else `package.standard`. */
std::string standard_origin(const Manifest& m, std::string_view package) {
    if (m.standard_profile) {
        return std::format("`profile.{}.standard`, for `{}`", *m.standard_profile, package);
    }
    return std::format("`package.standard` of `{}`", package);
}

using std::filesystem::path;

std::string upper(std::string_view text) {
    std::string out{text};
    std::ranges::transform(out, out.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    return out;
}

Source::Kind source_kind(const path& file) {
    if (const auto gpu = gpu_language(file)) {
        return *gpu == GpuLanguage::Cuda ? Source::Kind::Cuda : Source::Kind::Hip;
    }
    return file.extension() == ".c" ? Source::Kind::C : Source::Kind::Cxx;
}

/// The artifact-cache identity of every dependency: what cx knows about its inputs (the
/// toolchain is added by the backend). Members, path and external packages, modules,
/// resources, SYCL, build scripts and anything depending on them are never cached.
std::map<std::string, std::optional<std::string>> identities(const Resolution& res,
                                                             const std::map<std::string, PackageLayout>& layouts,
                                                             const std::vector<std::string>& members) {
    std::map<std::string, std::optional<std::string>> out;
    // res.packages is in dependency order, so dependencies come first.
    for (const auto& pkg : res.packages) {
        const auto* locked = res.lockfile.find(pkg.name);
        const bool stable_source =
            pkg.declaration.kind == Dependency::Kind::Registry || pkg.declaration.kind == Dependency::Kind::Git;
        if (pkg.is_external() || !stable_source || locked == nullptr || std::ranges::contains(members, pkg.name)) {
            out.emplace(pkg.name, std::nullopt);
            continue;
        }
        std::string text = std::format("cx {}\n{}\n{}\n{}\n{}\n", kVersion, pkg.name, locked->version, locked->source,
                                       locked->checksum.value_or(locked->commit.value_or("")));
        if (locked->revision != 1) {
            text += std::format("revision {}\n", locked->revision); // the same archive, built with other options
        }
        for (const auto& f : pkg.features) {
            text += "feature " + f + "\n";
        }
        // A patched build never matches an unpatched cache entry.
        for (const auto& p : locked->patches) {
            text += "patch " + p + "\n";
        }
        for (const auto& o : pkg.declaration.options) {
            text += "option " + o + "\n";
        }
        for (const auto& o : pkg.feature_options) {
            text += "option " + o + "\n";
        }
        const auto layout = layouts.find(pkg.name);
        if (layout != layouts.end() && !layout->second.module_units.empty()) {
            out.emplace(pkg.name, std::nullopt); // module interfaces are compiled by each consumer
            continue;
        }
        // Resources are copied from the package's sources and found through a generated header.
        if (layout != layouts.end() && !layout->second.resources.empty()) {
            out.emplace(pkg.name, std::nullopt);
            continue;
        }
        // GPU code also depends on the root's architectures and compiler (the backend adds the
        // toolkit and the resolved architectures). "native" means a different GPU on every
        // machine, and a wrong hit is worse than a miss: never cached.
        if (layout != layouts.end() && (layout->second.uses_cuda || layout->second.uses_hip)) {
            const auto& cuda = res.root.build.cuda;
            if (layout->second.uses_cuda && cuda && std::ranges::contains(cuda->architectures, "native")) {
                out.emplace(pkg.name, std::nullopt);
                continue;
            }
            for (const auto& [language, settings] :
                 {std::pair{"cuda", std::cref(res.root.build.cuda)}, std::pair{"hip", std::cref(res.root.build.hip)}}) {
                if (settings.get()) {
                    text += std::format("{} {}", language, settings.get()->compiler.value_or(""));
                    for (const auto& arch : settings.get()->architectures) {
                        text += " " + arch;
                    }
                    text += "\n";
                }
            }
        }
        // SYCL device images depend on the compiler's SYCL runtime and targets; not cached.
        if (pkg.manifest && pkg.manifest->build.sycl) {
            out.emplace(pkg.name, std::nullopt);
            continue;
        }
        if (pkg.manifest && pkg.manifest->has_build_scripts()) {
            out.emplace(pkg.name, std::nullopt); // generated code: not something cx can vouch for
            continue;
        }
        if (pkg.manifest) {
            auto manifest_text = fs::read_file(pkg.manifest->manifest_path());
            if (!manifest_text) {
                out.emplace(pkg.name, std::nullopt);
                continue;
            }
            text += *manifest_text;
        }
        bool known = true;
        for (const auto& dep : pkg.dependencies) {
            auto it = out.find(dep);
            if (it == out.end() || !it->second) {
                known = false;
                break;
            }
            text += "dependency " + dep + " " + *it->second + "\n";
        }
        out.emplace(pkg.name, known ? std::optional{sha256_hex(text)} : std::nullopt);
    }
    return out;
}

/// One package being planned.
struct PackageInput {
    std::string name;
    std::reference_wrapper<const Manifest> manifest;
    std::reference_wrapper<const PackageLayout> layout;
    std::vector<std::string> deps;
    std::vector<std::string> dev_deps;
    std::vector<std::string> features;
    bool member = false;
    bool tool = false;
};

class Planner {
public:
    Planner(const Resolution& res, const std::map<std::string, PackageLayout>& layouts, const PlanOptions& options)
        : res_(res), layouts_(layouts), options_(options) {
        plan_.members = options.members                      ? *options.members
                        : res.root.is_workspace_resolution() ? res.root.workspace_members
                                                             : std::vector<std::string>{res.root.name};
        plan_.tools = build_tools(res);
        plan_.manifest = res.root.manifest_path();
    }

    Result<Plan> run() {
        plan_.identities = identities(res_, layouts_, plan_.members);
        std::vector<PackageInput> packages;
        for (const auto& pkg : res_.packages) {
            if (pkg.kind != ResolvedPackage::Kind::Native) {
                note_external(pkg);
                continue;
            }
            const auto layout = layouts_.find(pkg.name);
            if (!pkg.manifest || layout == layouts_.end()) {
                continue;
            }
            const bool member = is_member(pkg.name);
            std::vector<std::string> dev;
            if (member) {
                for (const auto& d : pkg.manifest->dev_dependencies) {
                    if (res_.find(d.name) != nullptr) {
                        dev.push_back(d.name);
                    }
                }
            }
            packages.push_back(PackageInput{.name = pkg.name,
                                            .manifest = std::cref(*pkg.manifest),
                                            .layout = std::cref(layout->second),
                                            .deps = pkg.dependencies,
                                            .dev_deps = std::move(dev),
                                            .features = pkg.features,
                                            .member = member,
                                            .tool = std::ranges::contains(plan_.tools, pkg.name)});
        }
        // A host or provider build (no members) has nothing of the root's to build.
        if (!res_.root.is_workspace_resolution() && (!options_.members || is_member(res_.root.name))) {
            if (const auto layout = layouts_.find(res_.root.name); layout != layouts_.end()) {
                packages.push_back(PackageInput{.name = res_.root.name,
                                                .manifest = std::cref(res_.root),
                                                .layout = std::cref(layout->second),
                                                .deps = res_.root_dependencies,
                                                .dev_deps = res_.root_dev_dependencies,
                                                .features = res_.root_features,
                                                .member = is_member(res_.root.name)});
            }
        }
        for (const auto& pkg : packages) {
            if (auto planned = plan_package(pkg); !planned) {
                return forward_error(planned);
            }
        }
        for (const auto& pkg : packages) {
            if (!pkg.member) {
                continue;
            }
            for (const auto& t : pkg.layout.get().targets) {
                plan_executable(pkg, t);
            }
            plan_installed_resources(pkg);
        }
        return std::move(plan_);
    }

private:
    const Resolution& res_;
    const std::map<std::string, PackageLayout>& layouts_;
    const PlanOptions& options_;
    Plan plan_;

    [[nodiscard]] bool is_member(std::string_view name) const { return std::ranges::contains(plan_.members, name); }

    void unsupported(std::string reason) {
        if (!std::ranges::contains(plan_.unsupported_by_ninja, reason)) {
            plan_.unsupported_by_ninja.push_back(std::move(reason));
        }
    }

    /// A dependency cx doesn't build itself (system, pkg-config, vcpkg, Conan, xmake, plain CMake,
    /// configure, SCons): CMake adds it, for the Ninja backend as an external step (cmake_external.hpp).
    void note_external(const ResolvedPackage& pkg) {
        plan_.external_packages.push_back(pkg.name);
        // Its CMake project uses the cx package's CMake target, which only the CMake backend defines.
        for (const auto& dep : pkg.dependencies) {
            if (const auto* d = res_.find(dep); d != nullptr && d->kind == ResolvedPackage::Kind::Native) {
                unsupported(
                    std::format("dependency `{}` is built by CMake and uses the cx package `{}`", pkg.name, dep));
            }
        }
    }

    /// Links to the named dependencies: plan targets for cx packages with a library, packages otherwise.
    void add_links(TargetSettings& settings, const std::vector<std::string>& deps, Scope scope,
                   const std::set<std::string>& public_deps, bool split, const std::string& origin) {
        for (const auto& dep : deps) {
            const auto* pkg = res_.find(dep);
            const auto chosen = split && !public_deps.contains(dep) ? Scope::Private : scope;
            const bool native = pkg != nullptr && pkg->kind == ResolvedPackage::Kind::Native;
            settings.links.push_back({.value = {.kind = native ? Link::Kind::Target : Link::Kind::Package,
                                                .name = native ? library_target(dep) : dep,
                                                .package = dep},
                                      .scope = chosen,
                                      .origin = split && public_deps.contains(dep) ? origin + ", public" : origin});
        }
    }

    /// `[build]` defines, flags, include directories, link libraries and link flags, with
    /// cmake_gen's scopes: defines and flags are the target's own (`scope`), the rest are passed on
    /// (`public_scope`).
    static void add_build_settings(TargetSettings& settings, const Manifest& m, Scope scope, Scope public_scope) {
        const auto origin = std::format("[build] in `{}`", m.manifest_path().string());
        for (const auto& d : m.build.defines) {
            settings.defines.push_back({.value = d, .scope = scope, .origin = origin});
        }
        for (const auto& f : m.build.flags) {
            settings.flags.push_back({.value = f, .scope = scope, .origin = origin});
        }
        for (const auto& f : m.build.c_flags) {
            settings.c_flags.push_back({.value = f, .scope = scope, .origin = origin});
        }
        for (const auto& f : m.build.cxx_flags) {
            settings.cxx_flags.push_back({.value = f, .scope = scope, .origin = origin});
        }
        for (const auto& d : m.build.include_dirs) {
            settings.includes.push_back({.value = {.dir = m.root / d}, .scope = public_scope, .origin = origin});
        }
        for (const auto& l : m.build.link_libraries) {
            settings.links.push_back(
                {.value = {.kind = Link::Kind::Library, .name = l}, .scope = public_scope, .origin = origin});
        }
        for (const auto& f : m.build.link_flags) {
            settings.link_options.push_back({.value = f, .scope = public_scope, .origin = origin});
        }
    }

    /**
     * A target's standards: the package's own (`scope`), which what uses a library only gets as far as its
     * `interface-standard`, and the `c-standard` of a C++ package's C sources, which nobody else gets.
     */
    static void add_standards(TargetSettings& settings, const Manifest& m, std::string_view package, Scope scope) {
        const auto add = [&](Language language, int year, Scope s, std::string origin) {
            settings.standards.push_back(
                {.value = {.language = language, .year = year}, .scope = s, .origin = std::move(origin)});
        };
        if (scope == Scope::Private || !m.interface_standard) {
            add(m.language, m.standard, scope, standard_origin(m, package));
        } else {
            if (scope == Scope::Public) {
                add(m.language, m.standard, Scope::Private, standard_origin(m, package));
            }
            add(m.language, *m.interface_standard, Scope::Interface,
                std::format("`package.interface-standard` of `{}`", package));
        }
        if (m.c_standard && scope != Scope::Interface) {
            add(Language::C, *m.c_standard, Scope::Private, std::format("`package.c-standard` of `{}`", package));
        }
    }

    /// `[build.sycl]` when its features are on: `-fsycl` (and the root's `-fsycl-targets`), compiling
    /// and linking, passed on by libraries (their users are SYCL code too).
    void add_sycl(TargetSettings& settings, const PackageInput& pkg, Scope scope) const {
        const auto& sycl = pkg.manifest.get().build.sycl;
        if (!sycl || !std::ranges::all_of(sycl->required_features, [&](const std::string& f) {
                return std::ranges::contains(pkg.features, f);
            })) {
            return;
        }
        settings.sycl = true;
        std::vector<std::string> flags{"-fsycl"};
        if (const auto& root = res_.root.build.sycl; root && !root->targets.empty()) {
            std::string targets;
            for (const auto& t : root->targets) {
                targets += (targets.empty() ? "" : ",") + t;
            }
            flags.push_back("-fsycl-targets=" + targets);
        }
        for (const auto& f : flags) {
            settings.flags.push_back({.value = f, .scope = scope, .origin = "[build.sycl]"});
            settings.link_options.push_back({.value = f, .scope = scope, .origin = "[build.sycl]"});
        }
    }

    /// A target's CUDA and HIP sources: their standard, and the runtime it links (`scope`: PUBLIC on libraries).
    void add_gpu(PlannedTarget& t, const PackageInput& pkg, Scope scope) {
        const auto& m = pkg.manifest.get();
        const int package_standard = m.language == Language::Cxx ? m.standard : 17;
        const auto has = [&](Source::Kind kind) {
            return std::ranges::any_of(t.sources, [&](const Source& s) { return s.kind == kind; });
        };
        const auto runtime = [&](const std::string& name) {
            t.settings.links.push_back({.value = {.kind = Link::Kind::Package, .name = name, .package = name},
                                        .scope = scope,
                                        .origin = "the GPU runtime"});
            if (!std::ranges::contains(plan_.gpu_runtimes, name)) {
                plan_.gpu_runtimes.push_back(name);
            }
        };
        if (has(Source::Kind::Cuda)) {
            const auto& cuda = m.build.cuda;
            t.settings.cuda_standard = cuda && cuda->standard ? *cuda->standard : std::min(package_standard, 20);
            runtime("CUDA::cudart_static");
        }
        if (has(Source::Kind::Hip)) {
            const auto& hip = m.build.hip;
            t.settings.hip_standard = hip && hip->standard ? *hip->standard : package_standard;
            runtime("hip::host");
        }
    }

    static void add_features(TargetSettings& settings, const PackageInput& pkg, Scope scope) {
        for (const auto& f : pkg.features) {
            settings.defines.push_back({.value = feature_macro(pkg.name, f) + "=1",
                                        .scope = scope,
                                        .origin = std::format("feature `{}` of `{}`", f, pkg.name)});
        }
    }

    [[nodiscard]] path gen_dir(const std::string& package) const {
        return generated_dir(res_.root.target_dir(), package);
    }

    static bool has_gpu(const std::vector<Source>& sources) {
        return std::ranges::any_of(
            sources, [](const Source& s) { return s.kind == Source::Kind::Cuda || s.kind == Source::Kind::Hip; });
    }

    [[nodiscard]] std::vector<Source> sources_of(const std::vector<path>& files, const std::string& package) const {
        std::vector<Source> out;
        const auto gen = gen_dir(package);
        for (const auto& f : files) {
            const auto relative = f.lexically_relative(gen);
            out.push_back({.file = f,
                           .kind = source_kind(f),
                           .generated = !relative.empty() && relative.begin()->string() != ".."});
        }
        return out;
    }

    PlannedTarget base(const PackageInput& pkg, std::string id, TargetKind kind, Role role, std::string name) const {
        const auto& m = pkg.manifest.get();
        const auto& l = pkg.layout.get();
        return PlannedTarget{.id = std::move(id),
                             .kind = kind,
                             .role = role,
                             .package = pkg.name,
                             .name = std::move(name),
                             .root = m.root,
                             .manifest = m.manifest_path(),
                             .language = m.language,
                             .link_language = m.language == Language::Cxx || l.uses_cxx ? Language::Cxx : Language::C,
                             .member = pkg.member};
    }

    Result<void> plan_package(const PackageInput& pkg) {
        const auto& m = pkg.manifest.get();
        const auto& l = pkg.layout.get();
        if (!pkg.member && !pkg.tool && !l.has_library()) {
            return fail("dependency `{}` is not a library: it has no `include/` directory and no library "
                        "sources in `src/`",
                        pkg.name);
        }
        if (!l.module_units.empty() && (m.language != Language::Cxx || m.standard < 20)) {
            return fail("package `{}` has C++20 module units (`{}`), but its `package.standard` is {}; set it "
                        "to 20 or newer",
                        pkg.name, l.module_units.front().filename().string(), m.standard);
        }
        if (!l.module_units.empty() && m.public_standard() != m.standard) {
            return fail("package `{}` has C++20 module units (`{}`), whose importers must compile with the package's "
                        "own standard ({}), but its `package.interface-standard` is {}; remove it",
                        pkg.name, l.module_units.front().filename().string(), m.standard, m.public_standard());
        }
        if (m.import_std && (m.language != Language::Cxx || m.standard < 23)) {
            return fail("package `{}` sets `import-std = true`, which needs `package.standard = 23` or newer",
                        pkg.name);
        }
        const auto kind = pkg.member ? m.library_kind : LibraryKind::Static;
        if (l.has_library() && !l.compiles_library() && kind != LibraryKind::Static) {
            return fail("package `{}` sets `lib.kind = \"{}\"`, but its library has no sources in `src/` (a "
                        "header-only library is never compiled)",
                        pkg.name, to_string(kind));
        }
        record_ninja_limits(pkg);
        plan_generators(pkg);
        if (!l.resources.empty()) {
            plan_.resource_headers.push_back({.package = pkg.name, .language = m.language, .member = pkg.member});
        }
        if (l.has_library()) {
            auto public_deps = public_dependencies(res_, m, l, pkg.deps, pkg.member && options_.warn);
            if (!public_deps) {
                return forward_error(public_deps);
            }
            if (!l.compiles_library()) {
                plan_library(pkg, library_target(pkg.name), TargetKind::InterfaceLibrary, *public_deps);
            } else {
                if (kind != LibraryKind::Shared) {
                    plan_library(pkg, library_target(pkg.name), TargetKind::StaticLibrary, *public_deps);
                }
                if (kind != LibraryKind::Static) {
                    plan_library(pkg, library_target(pkg.name) + (kind == LibraryKind::Both ? "_shared" : ""),
                                 TargetKind::SharedLibrary, *public_deps);
                }
            }
        }
        if (pkg.tool && !pkg.member) {
            plan_tools(pkg);
        }
        return {};
    }

    void record_ninja_limits(const PackageInput& pkg) {
        const auto& m = pkg.manifest.get();
        const auto& l = pkg.layout.get();
        if (m.cmake_build) {
            unsupported(std::format("`{}` sets `build = \"cmake\"`", pkg.name));
        }
        if (fs::is_regular_file(m.root / "build.cmake")) {
            unsupported(std::format("`{}` has a `build.cmake`", pkg.name));
        }

        if (l.uses_cuda && m.build.cuda && m.build.cuda->separable_compilation) {
            unsupported(std::format("`{}` uses CUDA's separable compilation (a device link step)", pkg.name));
        }
    }

    void plan_generators(const PackageInput& pkg) {
        const auto& m = pkg.manifest.get();
        const auto out = gen_dir(pkg.name);
        const auto expand = [&](std::string text) {
            for (const auto& [key, value] : {std::pair{std::string{"{out}"}, out.generic_string()},
                                             std::pair{std::string{"{root}"}, m.root.generic_string()}}) {
                for (std::size_t pos = 0; (pos = text.find(key, pos)) != std::string::npos; pos += value.size()) {
                    text.replace(pos, key.size(), value);
                }
            }
            return text;
        };
        for (const auto& g : m.generators) {
            PlannedGenerator planned{.package = pkg.name,
                                     .command = {},
                                     .inputs = generator_inputs(m, g.inputs),
                                     .outputs = {},
                                     .working_dir = m.root,
                                     .manifest = m.manifest_path()};
            for (const auto& word : g.command) {
                planned.command.push_back(expand(word));
            }
            for (const auto& o : g.outputs) {
                planned.outputs.push_back((out / o).lexically_normal());
            }
            plan_.generators.push_back(std::move(planned));
        }
    }

    void plan_library(const PackageInput& pkg, std::string id, TargetKind kind,
                      const std::set<std::string>& public_deps) {
        const auto& m = pkg.manifest.get();
        const auto& l = pkg.layout.get();
        const bool interface = kind == TargetKind::InterfaceLibrary;
        const bool shared = kind == TargetKind::SharedLibrary;
        const auto pub = interface ? Scope::Interface : Scope::Public;
        const auto lib_kind = pkg.member ? m.library_kind : LibraryKind::Static;
        auto t = base(pkg, std::move(id), kind, Role::Library, pkg.name);
        t.group = pkg.member ? Group::Default : Group::OnDemand;
        if (!interface) {
            std::vector<path> files = l.library_sources;
            t.sources = sources_of(files, pkg.name);
            for (const auto& unit : l.module_units) {
                if (!std::ranges::contains(files, unit)) {
                    t.sources.push_back({.file = unit, .kind = Source::Kind::ModuleUnit});
                }
            }
        }
        auto& s = t.settings;
        const auto layout_origin = std::format("the layout of `{}`", pkg.name);
        // In cmake_gen's order: the target's own directories, then [build], then generated headers.
        if (l.has_include_dir) {
            s.includes.push_back(
                {.value = {.dir = m.root / "include", .system = !pkg.member}, .scope = pub, .origin = layout_origin});
        }
        if (!interface) {
            s.includes.push_back({.value = {.dir = path{"cx_export"} / to_identifier(pkg.name),
                                            .system = !pkg.member,
                                            .in_build_tree = true},
                                  .scope = Scope::Public,
                                  .origin = "the export header"});
            if (l.has_src_dir) {
                s.includes.push_back(
                    {.value = {.dir = m.root / "src"}, .scope = Scope::Private, .origin = layout_origin});
            }
            if (!shared) {
                s.defines.push_back({.value = upper(to_identifier(pkg.name)) + "_STATIC_DEFINE",
                                     .scope = Scope::Public,
                                     .origin = "a static library's export header"});
            } else {
                s.defines.push_back({.value = t.id + "_EXPORTS",
                                     .scope = Scope::Private,
                                     .origin = "the shared library's export header"});
            }
            s.position_independent = true;
            s.hidden_visibility = shared;
            // Exactly one export header per package: the shared library's with `kind = "both"`.
            if (shared || lib_kind != LibraryKind::Both) {
                t.export_header = pkg.name + "/" + (m.language == Language::C ? "export.h" : "export.hpp");
                t.export_symbol =
                    library_target(pkg.name) + (lib_kind == LibraryKind::Both ? "_shared" : "") + "_EXPORTS";
            }
        }
        add_standards(s, m, pkg.name, pub);
        if (m.import_std) {
            s.import_std = pub;
        }
        add_sycl(s, pkg, pub);
        if (!interface) {
            add_gpu(t, pkg, pub);
        }
        const auto dep_origin = std::format("a dependency of `{}`", pkg.name);
        add_links(s, pkg.deps, pub, public_deps, !interface, dep_origin);
        add_build_settings(s, m, interface ? Scope::Interface : Scope::Private, pub);
        if (!l.resources.empty()) {
            // Public: the library's headers may use resource_dir() too.
            s.includes.push_back({.value = {.dir = path{"cx_resources"} / to_identifier(pkg.name),
                                            .system = true,
                                            .in_build_tree = true},
                                  .scope = pub,
                                  .origin = "[[resource]]"});
        }
        if (!m.generators.empty()) {
            s.includes.push_back({.value = {.dir = gen_dir(pkg.name), .system = !pkg.member},
                                  .scope = pub,
                                  .origin = "[[generate]] outputs"});
        }
        add_features(s, pkg, pub);
        if (pkg.member && !interface) {
            s.warnings = has_gpu(t.sources) ? Warnings::CAndCxxOnly : Warnings::On;
            s.lints = effective_lints(m);
            t.profile_settings = true;
            t.precompiled_headers = m.build.precompiled_headers;
            t.unity = options_.unity;
        }
        plan_.targets.push_back(std::move(t));
    }

    void plan_tools(const PackageInput& pkg) {
        const auto& m = pkg.manifest.get();
        const auto& l = pkg.layout.get();
        for (const auto* target : l.of(Target::Kind::Bin)) {
            auto t = base(pkg, executable_target(pkg.name, *target, plan_.members.size() > 1), TargetKind::Executable,
                          Role::Tool, target->name);
            t.group = Group::OnDemand;
            t.sources = sources_of(target->sources, pkg.name);
            auto& s = t.settings;
            add_standards(s, m, pkg.name, Scope::Private);
            if (m.import_std) {
                s.import_std = Scope::Private;
            }
            if (l.has_src_dir) {
                s.includes.push_back({.value = {.dir = m.root / "src"},
                                      .scope = Scope::Private,
                                      .origin = std::format("the layout of `{}`", pkg.name)});
            }
            if (l.has_library()) {
                s.links.push_back(
                    {.value = {.kind = Link::Kind::Target, .name = library_target(pkg.name), .package = pkg.name},
                     .scope = Scope::Private,
                     .origin = "the package's library"});
            }
            add_links(s, pkg.deps, Scope::Private, {}, false, std::format("a dependency of `{}`", pkg.name));
            add_features(s, pkg, Scope::Private);
            plan_.targets.push_back(std::move(t));
        }
    }

    /// The cx packages `start` needs, directly or not (`skip` left out), sorted.
    [[nodiscard]] std::set<std::string> dependency_closure(std::vector<std::string> start,
                                                           const std::string& skip) const {
        std::set<std::string> out;
        while (!start.empty()) {
            const auto dep = start.back();
            start.pop_back();
            const auto* pkg = res_.find(dep);
            if (dep == skip || pkg == nullptr || pkg->kind != ResolvedPackage::Kind::Native ||
                !out.insert(dep).second) {
                continue;
            }
            start.insert(start.end(), pkg->dependencies.begin(), pkg->dependencies.end());
        }
        return out;
    }

    /// What goes next to a member's program: its package's `[[resource]]` entries that apply to
    /// it, and every resource of the cx packages it links: a workspace member's next to the
    /// program too (its header looks there), a dependency's below `<dependency>/`.
    [[nodiscard]] std::vector<ProgramResource> program_resources(const PackageInput& pkg, const Target& t) const {
        std::vector<ProgramResource> out;
        const auto& m = pkg.manifest.get();
        for (const auto& r : pkg.layout.get().resources) {
            if (resource_applies(m.resources[r.entry], t)) {
                out.push_back({.destination = r.destination, .source = r.source, .package = pkg.name});
            }
        }
        auto start = pkg.deps;
        if (t.kind != Target::Kind::Bin) {
            start.insert(start.end(), pkg.dev_deps.begin(), pkg.dev_deps.end());
        }
        for (const auto& dep : dependency_closure(std::move(start), pkg.name)) {
            const auto layout = layouts_.find(dep);
            if (layout == layouts_.end()) {
                continue;
            }
            for (const auto& r : layout->second.resources) {
                out.push_back({.destination = is_member(dep) ? r.destination : dep + "/" + r.destination,
                               .source = r.source,
                               .package = dep});
            }
        }
        return out;
    }

    /// `cx install`: the resources the installed binaries read, into `share/<package>/`.
    void plan_installed_resources(const PackageInput& pkg) {
        const auto& m = pkg.manifest.get();
        std::vector<const Target*> bins;
        for (const auto* t : pkg.layout.get().of(Target::Kind::Bin)) {
            if (features_enabled(*t, pkg.features)) {
                bins.push_back(t);
            }
        }
        if (bins.empty()) {
            return;
        }
        const auto add = [&](const std::string& package, const ResourceFile& file) {
            const auto parent = std::filesystem::path{file.destination}.parent_path().generic_string();
            plan_.installed_resources.emplace_back(file.source,
                                                   "share/" + package + (parent.empty() ? "" : "/" + parent));
        };
        for (const auto& r : pkg.layout.get().resources) {
            if (std::ranges::any_of(bins,
                                    [&](const Target* t) { return resource_applies(m.resources[r.entry], *t); })) {
                add(pkg.name, r);
            }
        }
        for (const auto& dep : dependency_closure(pkg.deps, pkg.name)) {
            if (const auto layout = layouts_.find(dep); layout != layouts_.end()) {
                for (const auto& r : layout->second.resources) {
                    add(dep, r);
                }
            }
        }
    }

    void plan_executable(const PackageInput& pkg, const Target& target) {
        const auto& m = pkg.manifest.get();
        const auto& l = pkg.layout.get();
        const auto role = target.kind == Target::Kind::Bin       ? Role::Bin
                          : target.kind == Target::Kind::Example ? Role::Example
                          : target.kind == Target::Kind::Bench   ? Role::Bench
                          : target.kind == Target::Kind::Test    ? Role::Test
                                                                 : Role::Fuzz;
        auto t = base(pkg, executable_target(pkg.name, target, plan_.members.size() > 1), TargetKind::Executable, role,
                      target.name);
        t.group = role == Role::Bin       ? Group::Default
                  : role == Role::Example ? Group::Examples
                  : role == Role::Bench   ? Group::Benches
                  : role == Role::Test    ? Group::Tests
                                          : Group::Fuzz;
        if (!features_enabled(target, pkg.features)) {
            std::string features;
            for (const auto& f : target.required_features) {
                features += " \"" + f + "\"";
            }
            t.skipped = "it requires the features" + features;
        }
        t.output_subdir = role == Role::Example ? "examples"
                          : role == Role::Bench ? "benches"
                          : role == Role::Fuzz  ? "fuzz"
                                                : "";
        t.sources = sources_of(target.sources, pkg.name);
        t.resources = !l.resources.empty();
        const bool compiled_lib = l.compiles_library();
        t.rpath_origin = m.library_kind != LibraryKind::Static && compiled_lib;
        if (!t.skipped) {
            t.program_resources = program_resources(pkg, target);
            t.resources = t.resources || !t.program_resources.empty();
        }
        if (role == Role::Test) {
            t.harness = target.harness;
            t.test_name = plan_.members.size() > 1 ? package_file_name(pkg.name) + "/" + target.name : target.name;
        }
        auto& s = t.settings;
        const auto layout_origin = std::format("the layout of `{}`", pkg.name);
        if (t.resources) {
            s.includes.push_back({.value = {.dir = path{"cx_resources"} / to_identifier(pkg.name),
                                            .system = true,
                                            .in_build_tree = true},
                                  .scope = Scope::Private,
                                  .origin = "[[resource]]"});
        }
        add_standards(s, m, pkg.name, Scope::Private);
        if (m.import_std) {
            s.import_std = Scope::Private;
        }
        if (l.has_src_dir) {
            s.includes.push_back({.value = {.dir = m.root / "src"}, .scope = Scope::Private, .origin = layout_origin});
        }
        if (!m.generators.empty() && !l.has_library()) {
            s.includes.push_back(
                {.value = {.dir = gen_dir(pkg.name)}, .scope = Scope::Private, .origin = "[[generate]] outputs"});
        }
        if (l.has_library()) {
            // With `both`, programs use the shared library, as a program installed with it would.
            const bool use_shared = m.library_kind == LibraryKind::Both && compiled_lib;
            s.links.push_back({.value = {.kind = Link::Kind::Target,
                                         .name = library_target(pkg.name) + (use_shared ? "_shared" : ""),
                                         .package = pkg.name},
                               .scope = Scope::Private,
                               .origin = "the package's library"});
        }
        // The package's own programs use its private dependencies too.
        add_links(s, pkg.deps, Scope::Private, {}, false, std::format("a dependency of `{}`", pkg.name));
        if (role != Role::Bin) {
            add_links(s, pkg.dev_deps, Scope::Private, {}, false, std::format("a dev-dependency of `{}`", pkg.name));
        }
        add_build_settings(s, m, Scope::Private, Scope::Private);
        s.warnings = has_gpu(t.sources) ? Warnings::CAndCxxOnly : Warnings::On;
        s.lints = effective_lints(m);
        add_sycl(s, pkg, Scope::Private);
        add_gpu(t, pkg, Scope::Private);
        t.profile_settings = true;
        if (!m.build.precompiled_headers.empty()) {
            // The static library's precompiled header serves its programs too.
            if (compiled_lib && m.library_kind == LibraryKind::Static) {
                t.reuse_pch_from = library_target(pkg.name);
            } else {
                t.precompiled_headers = m.build.precompiled_headers;
            }
        }
        t.unity = options_.unity;
        if (!l.has_library()) {
            add_features(s, pkg, Scope::Private);
        }
        plan_.targets.push_back(std::move(t));
    }
};

/// Adds `item` unless it is there.
template <typename T>
void add_unique(std::vector<T>& list, const T& item) {
    if (!std::ranges::contains(list, item)) {
        list.push_back(item);
    }
}

} // namespace

std::optional<std::reference_wrapper<const PlannedTarget>> Plan::find(std::string_view id) const {
    const auto it = std::ranges::find(targets, id, &PlannedTarget::id);
    return it == targets.end() ? std::nullopt : std::optional{std::cref(*it)};
}

std::optional<std::reference_wrapper<const PlannedTarget>> Plan::library(std::string_view package) const {
    return find(library_target(package));
}

Result<Plan> plan(const Resolution& resolution, const std::map<std::string, PackageLayout>& layouts,
                  const PlanOptions& options) {
    return Planner{resolution, layouts, options}.run();
}

Usage usage(const Plan& plan, const PlannedTarget& target,
            const std::function<std::optional<Usage>(const std::string&)>& external) {
    Usage out;
    std::set<std::string> seen;
    const auto merge_external = [&](const std::string& package) {
        if (!external || !seen.insert("package:" + package).second) {
            return;
        }
        const auto given = external(package);
        if (!given) {
            return;
        }
        for (const auto& d : given->defines) {
            add_unique(out.defines, d);
        }
        for (const auto& inc : given->includes) {
            if (!std::ranges::contains(out.includes, inc.dir, &Include::dir)) {
                out.includes.push_back(inc);
            }
        }
        for (const auto& f : given->flags) {
            add_unique(out.flags, f);
        }
    };
    const std::function<void(const PlannedTarget&, bool)> visit = [&](const PlannedTarget& t, bool own) {
        for (const auto& link : t.settings.links) {
            // A target passes on its Public and Interface links; its own Private ones count only for itself.
            if (!own && link.scope == Scope::Private) {
                continue;
            }
            if (link.value.kind == Link::Kind::Package) {
                merge_external(link.value.name);
                continue;
            }
            if (link.value.kind != Link::Kind::Target) {
                continue;
            }
            const auto dep = plan.find(link.value.name);
            if (!dep || !seen.insert(link.value.name).second) {
                continue;
            }
            const auto& s = dep->get().settings;
            for (const auto& d : s.defines) {
                if (d.scope != Scope::Private) {
                    add_unique(out.defines, d.value);
                }
            }
            for (const auto& inc : s.includes) {
                if (inc.scope != Scope::Private && !std::ranges::contains(out.includes, inc.value.dir, &Include::dir)) {
                    out.includes.push_back(inc.value);
                }
            }
            for (const auto& st : s.standards) {
                if (st.scope != Scope::Private) {
                    auto& year = out.standards[st.value.language];
                    year = std::max(year, st.value.year);
                }
            }
            out.import_std = out.import_std || (s.import_std && *s.import_std != Scope::Private);
            for (const auto& f : s.flags) {
                if (f.scope != Scope::Private) {
                    add_unique(out.flags, f.value);
                }
            }
            for (const auto& f : s.c_flags) {
                if (f.scope != Scope::Private) {
                    add_unique(out.c_flags, f.value);
                }
            }
            for (const auto& f : s.cxx_flags) {
                if (f.scope != Scope::Private) {
                    add_unique(out.cxx_flags, f.value);
                }
            }
            visit(dep->get(), false);
        }
    };
    visit(target, true);
    return out;
}

std::vector<std::string> link_closure(const Plan& plan, const PlannedTarget& target) {
    std::set<std::string> seen;
    std::vector<std::string> todo;
    const auto push_links = [&](const PlannedTarget& t) {
        for (const auto& link : t.settings.links) {
            if (link.value.kind == Link::Kind::Target) {
                todo.push_back(link.value.name);
            }
        }
    };
    push_links(target);
    while (!todo.empty()) {
        const auto id = todo.back();
        todo.pop_back();
        if (!seen.insert(id).second) {
            continue;
        }
        if (const auto t = plan.find(id)) {
            push_links(t->get());
        }
    }
    std::vector<std::string> out;
    // Dependents before their dependencies: the plan lists dependencies first.
    for (auto it = plan.targets.rbegin(); it != plan.targets.rend(); ++it) {
        if (seen.contains(it->id)) {
            out.push_back(it->id);
        }
    }
    return out;
}

} // namespace cx::build_model

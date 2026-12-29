/**
 * @file layout.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Finding a package's targets from its directory layout and `[[bin]]`-style entries.
 */
#include "cx/project/layout.hpp"

#include "cx/support/fs.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <format>
#include <iterator>
#include <map>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

namespace cx {
namespace {

using std::filesystem::path;

constexpr std::array kCSourceExtensions{".c"};
constexpr std::array kCxxSourceExtensions{".cpp", ".cc", ".cxx", ".c++"};

bool is_c_source(const path& p) { return std::ranges::contains(kCSourceExtensions, p.extension().string()); }
bool is_cxx_source(const path& p) { return std::ranges::contains(kCxxSourceExtensions, p.extension().string()); }

std::optional<GpuLanguage> gpu_language_of(const path& p) {
    const auto ext = p.extension().string();
    if (ext == ".cu") {
        return GpuLanguage::Cuda;
    }
    if (ext == ".hip") {
        return GpuLanguage::Hip;
    }
    return std::nullopt;
}

bool is_source(const path& p) { return is_c_source(p) || is_cxx_source(p) || gpu_language_of(p).has_value(); }

/** `[build.cuda]` or `[build.hip]` of a package, for a GPU language. */
const std::optional<GpuSettings>& gpu_settings(const Manifest& m, GpuLanguage language) {
    return language == GpuLanguage::Cuda ? m.build.cuda : m.build.hip;
}

/** Programs with GPU sources only exist with the GPU section's `required-features`. */
void require_gpu_features(PackageLayout& layout, const Manifest& m) {
    for (auto& t : layout.targets) {
        for (const auto& source : t.sources) {
            const auto language = gpu_language_of(source);
            if (!language || !gpu_settings(m, *language)) {
                continue;
            }
            for (const auto& feature : gpu_settings(m, *language)->required_features) {
                if (!std::ranges::contains(t.required_features, feature)) {
                    t.required_features.push_back(feature);
                }
            }
        }
    }
}

constexpr std::array kModuleExtensions{".cppm", ".ixx", ".mpp", ".cxxm", ".c++m"};
bool is_module_unit(const path& p) { return std::ranges::contains(kModuleExtensions, p.extension().string()); }

void note_language(PackageLayout& layout, const path& source) {
    layout.uses_c = layout.uses_c || is_c_source(source);
    layout.uses_cxx = layout.uses_cxx || is_cxx_source(source);
    const auto gpu = gpu_language_of(source);
    layout.uses_cuda = layout.uses_cuda || gpu == GpuLanguage::Cuda;
    layout.uses_hip = layout.uses_hip || gpu == GpuLanguage::Hip;
}

/// Number of components in a relative path.
std::size_t depth(const path& relative) {
    return static_cast<std::size_t>(std::distance(relative.begin(), relative.end()));
}

Result<void> check_name(const std::string& name, const path& where, Target::Kind kind) {
    if (!is_valid_name(name)) {
        return fail("`{}`: {} names use letters, digits, `-` and `_`, starting with a letter", where.string(),
                    to_string(kind));
    }
    return {};
}

/// The targets in a directory like examples/: each top-level source file is one,
/// and so is each subdirectory with a top-level main.* (all its sources). With
/// `require_main`, a subdirectory without main.* is an error instead of helpers.
Result<std::vector<Target>> scan_target_dir(const path& dir, Target::Kind kind, bool require_main,
                                            const std::vector<path>& files) {
    std::vector<Target> out;
    std::map<std::string, std::vector<path>> grouped; // subdirectory -> its sources
    for (const auto& file : files) {
        if (!is_source(file)) {
            continue;
        }
        const auto relative = file.lexically_relative(dir);
        if (depth(relative) == 1) {
            Target t{.kind = kind, .name = file.stem().string(), .sources = {file}};
            if (auto checked = check_name(t.name, file, kind); !checked) {
                return forward_error(checked);
            }
            out.push_back(std::move(t));
        } else {
            grouped[relative.begin()->string()].push_back(file);
        }
    }
    for (auto& [name, sources] : grouped) {
        const bool has_main = std::ranges::any_of(sources, [&](const path& p) {
            return p.parent_path() == dir / name && p.stem() == "main";
        });
        if (!has_main) {
            if (require_main) {
                return fail("`{}` has no `main.cpp` (or `main.c`): each directory in `{}` is one {} built from it",
                            (dir / name).string(), dir.string(), to_string(kind));
            }
            continue; // helpers shared by the single-file targets
        }
        Target t{.kind = kind, .name = name, .sources = std::move(sources)};
        if (auto checked = check_name(t.name, dir / name, kind); !checked) {
            return forward_error(checked);
        }
        out.push_back(std::move(t));
    }
    return out;
}

/// Adds the targets found in a directory, checking that names are unique.
Result<void> add_targets(PackageLayout& layout, std::vector<Target> found) {
    for (auto& t : found) {
        if (const auto* existing = layout.find(t.kind, t.name)) {
            return fail("{} `{}` is defined twice: by `{}` and by `{}`", to_string(t.kind), t.name,
                        existing->sources.front().string(), t.sources.front().string());
        }
        for (const auto& s : t.sources) {
            note_language(layout, s);
        }
        layout.targets.push_back(std::move(t));
    }
    return {};
}

std::string_view conventional_dir(Target::Kind kind) {
    switch (kind) {
    case Target::Kind::Bin: return "src/bin";
    case Target::Kind::Example: return "examples";
    case Target::Kind::Bench: return "benches";
    case Target::Kind::Test: return "tests";
    case Target::Kind::Fuzz: return "fuzz";
    }
    return "";
}

/// Applies `[[bin]]` / `[[example]]` / `[[bench]]` entries.
Result<void> apply_specs(PackageLayout& layout, const Manifest& m, Target::Kind kind,
                         const std::vector<TargetSpec>& specs) {
    for (const auto& spec : specs) {
        auto existing = std::ranges::find_if(layout.targets, [&](const Target& t) {
            return t.kind == kind && t.name == spec.name;
        });
        if (!spec.path) {
            if (existing == layout.targets.end()) {
                return fail("`[[{0}]]` `{1}` has no `path`, and there is no `{2}/{1}.cpp` or `{2}/{1}/main.cpp`; "
                            "add `path = \"...\"`",
                            to_string(kind), spec.name, conventional_dir(kind));
            }
            existing->required_features = spec.required_features;
            existing->harness = spec.harness;
            continue;
        }
        const auto file = (m.root / *spec.path).lexically_normal();
        if (!fs::is_regular_file(file) || !is_source(file)) {
            return fail("`[[{}]]` `{}`: `{}` is not a C or C++ source file", to_string(kind), spec.name,
                        file.string());
        }
        // A main.* outside src/ itself brings the rest of its directory along.
        std::vector<path> sources{file};
        if (file.stem() == "main" && file.parent_path() != m.root / "src") {
            auto all = fs::list_files(file.parent_path(), true);
            if (!all) {
                return forward_error(all);
            }
            sources.clear();
            std::ranges::copy_if(*all, std::back_inserter(sources), is_source);
        }
        if (existing != layout.targets.end()) {
            if (existing->sources != sources) {
                return fail("{} `{}` is defined twice: by `{}` and by `[[{}]]` with path `{}`; rename one of them",
                            to_string(kind), spec.name, existing->sources.front().string(), to_string(kind),
                            *spec.path);
            }
            existing->required_features = spec.required_features;
            existing->harness = spec.harness;
            continue;
        }
        // Sources claimed by an explicit target are not library sources.
        std::erase_if(layout.library_sources, [&](const path& p) { return std::ranges::contains(sources, p); });
        for (const auto& s : sources) {
            note_language(layout, s);
        }
        layout.targets.push_back({.kind = kind,
                                  .name = spec.name,
                                  .sources = std::move(sources),
                                  .required_features = spec.required_features,
                                  .harness = spec.harness});
    }
    return {};
}

/// `[test] framework` for every test program, then `[test.programs.<name>]`.
Result<void> apply_test_frameworks(PackageLayout& layout, const Manifest& m) {
    for (auto& t : layout.targets) {
        if (t.kind == Target::Kind::Test) {
            t.harness = m.test.framework;
        }
    }
    for (const auto& spec : m.tests) {
        auto it = std::ranges::find_if(
            layout.targets, [&](const Target& t) { return t.kind == Target::Kind::Test && t.name == spec.name; });
        if (it == layout.targets.end()) {
            return fail("`[test.programs.{0}]`: there is no test program `{0}` (`tests/{0}.cpp` or "
                        "`tests/{0}/main.cpp`)",
                        spec.name);
        }
        it->harness = spec.harness;
    }
    return {};
}

/// How `[[resource]] targets` names a kind of program: `bin`, `example`, `bench`, `test` or `fuzz`.
std::string_view resource_kind(Target::Kind kind) {
    switch (kind) {
    case Target::Kind::Bin: return "bin";
    case Target::Kind::Example: return "example";
    case Target::Kind::Bench: return "bench";
    case Target::Kind::Test: return "test";
    case Target::Kind::Fuzz: return "fuzz";
    }
    return "bin";
}

/// Every `[[resource]] targets` entry must name a program the package has.
Result<void> check_resource_targets(const PackageLayout& layout, const Manifest& m) {
    for (const auto& spec : m.resources) {
        for (const auto& wanted : spec.targets) {
            const bool found = std::ranges::any_of(layout.targets, [&](const Target& t) {
                return std::format("{}:{}", resource_kind(t.kind), t.name) == wanted;
            });
            if (!found) {
                return fail("`[[resource]]` targets `{}`, but package `{}` has no such program; the programs are "
                            "named as `cx build` builds them (`bin:<name>`, `example:<name>`, `bench:<name>`, "
                            "`test:<name>`)",
                            wanted, m.name);
            }
        }
    }
    return {};
}

} // namespace

std::string_view to_string(Target::Kind kind) {
    switch (kind) {
    case Target::Kind::Bin: return "binary";
    case Target::Kind::Example: return "example";
    case Target::Kind::Bench: return "bench";
    case Target::Kind::Test: return "test";
    case Target::Kind::Fuzz: return "fuzz";
    }
    return "target";
}

std::vector<const Target*> PackageLayout::of(Target::Kind kind) const {
    std::vector<const Target*> out;
    for (const auto& t : targets) {
        if (t.kind == kind) {
            out.push_back(&t);
        }
    }
    return out;
}

const Target* PackageLayout::find(Target::Kind kind, std::string_view name) const {
    auto it = std::ranges::find_if(targets, [&](const Target& t) { return t.kind == kind && t.name == name; });
    return it == targets.end() ? nullptr : &*it;
}

namespace {

/** `[lib] modules`' files: every glob must match a module unit, and nothing else. */
Result<std::vector<path>> expand_module_units(const Manifest& m) {
    std::vector<path> out;
    if (!m.lib_modules) {
        return out;
    }
    for (const auto& glob : m.lib_modules->files) {
        // Only the directory before the first wildcard is listed, never the whole package.
        path base;
        for (const auto& part : path{glob}) {
            if (part.string().find_first_of("*?[") != std::string::npos) {
                break;
            }
            base /= part;
        }
        std::vector<path> candidates;
        if (fs::is_regular_file(m.root / base)) {
            candidates.push_back(m.root / base);
        } else if (fs::is_directory(m.root / base)) {
            auto listed = fs::list_files(m.root / base, true);
            if (!listed) {
                return forward_error(listed);
            }
            candidates = std::move(*listed);
        }
        bool matched = false;
        for (const auto& file : candidates) {
            const auto relative = file.lexically_relative(m.root).generic_string();
            if (relative.starts_with("target/") || relative.starts_with(".git/") ||
                !fs::glob_match(glob, relative)) {
                continue;
            }
            if (!is_module_unit(file)) {
                return fail("`lib.modules` files `{}` matches `{}`, which is not a module unit (expected one of "
                            ".cppm, .ixx, .mpp, .cxxm, .c++m)",
                            glob, relative);
            }
            matched = true;
            if (!std::ranges::contains(out, file)) {
                out.push_back(file);
            }
        }
        if (!matched) {
            return fail("`lib.modules` files `{}` matches nothing in `{}`; fix the path in cx.toml", glob,
                        m.root.string());
        }
    }
    std::ranges::sort(out);
    return out;
}

} // namespace

Result<PackageLayout> scan_layout(const Manifest& m) {
    const auto& root = m.root;
    PackageLayout layout;
    layout.has_include_dir = fs::is_directory(root / "include");
    layout.has_src_dir = fs::is_directory(root / "src");

    auto src_files = fs::list_files(root / "src", true);
    if (!src_files) {
        return forward_error(src_files);
    }
    std::vector<path> bin_files;
    std::optional<path> main_source;
    for (const auto& src : *src_files) {
        if (is_module_unit(src)) {
            layout.module_units.push_back(src);
            layout.uses_cxx = true;
            continue;
        }
        if (!is_source(src)) {
            continue;
        }
        const auto relative = src.lexically_relative(root / "src");
        if (depth(relative) == 1 && src.stem() == "main") {
            if (main_source) {
                return fail("package at `{}` has more than one main source (`{}` and `{}`)", root.string(),
                            main_source->filename().string(), src.filename().string());
            }
            main_source = src;
        } else if (*relative.begin() == "bin" && depth(relative) > 1) {
            bin_files.push_back(src);
        } else {
            layout.library_sources.push_back(src);
            note_language(layout, src);
        }
    }

    std::vector<Target> main_target;
    if (main_source) {
        main_target.push_back({.kind = Target::Kind::Bin,
                               .name = std::string{package_base_name(m.name)},
                               .sources = {*main_source},
                               .is_main = true});
    }
    auto added = add_targets(layout, std::move(main_target)).and_then([&] {
        return scan_target_dir(root / "src" / "bin", Target::Kind::Bin, true, bin_files);
    });
    auto result = std::move(added).and_then([&](std::vector<Target> bins) { return add_targets(layout, bins); });
    constexpr std::array kTargetDirs{std::pair{Target::Kind::Example, "examples"},
                                     std::pair{Target::Kind::Bench, "benches"}};
    for (const auto& entry : kTargetDirs) {
        result = std::move(result)
                     .and_then([&] { return fs::list_files(root / entry.second, true); })
                     .and_then([&](const std::vector<path>& files) {
                         return scan_target_dir(root / entry.second, entry.first, false, files);
                     })
                     .and_then([&](std::vector<Target> found) { return add_targets(layout, std::move(found)); });
    }
    // fuzz/ like benches/, except fuzz/corpus/, which holds inputs, not code.
    result = std::move(result)
                 .and_then([&] { return fs::list_files(root / "fuzz", true); })
                 .and_then([&](std::vector<path> files) {
                     std::erase_if(files, [&](const path& f) {
                         const auto relative = f.lexically_relative(root / "fuzz");
                         return !relative.empty() && *relative.begin() == "corpus";
                     });
                     return scan_target_dir(root / "fuzz", Target::Kind::Fuzz, false, files);
                 })
                 .and_then([&](std::vector<Target> found) { return add_targets(layout, std::move(found)); });
    // Each top-level file in tests/ is a test, and so is each subdirectory with a
    // top-level main.* (built from all its sources). Other subdirectories hold helpers.
    result = std::move(result)
                 .and_then([&] { return fs::list_files(root / "tests", true); })
                 .and_then([&](const std::vector<path>& tests) {
                     std::vector<Target> found;
                     std::map<std::string, std::vector<path>> grouped;
                     for (const auto& test : tests) {
                         if (!is_source(test)) {
                             continue;
                         }
                         const auto relative = test.lexically_relative(root / "tests");
                         if (depth(relative) == 1) {
                             // Not name-checked: test file names have always been free-form.
                             found.push_back(
                                 {.kind = Target::Kind::Test, .name = test.stem().string(), .sources = {test}});
                         } else {
                             grouped[relative.begin()->string()].push_back(test);
                         }
                     }
                     for (auto& [name, sources] : grouped) {
                         const bool has_main = std::ranges::any_of(sources, [&](const path& p) {
                             return p.parent_path() == root / "tests" / name && p.stem() == "main";
                         });
                         if (has_main) {
                             found.push_back({.kind = Target::Kind::Test, .name = name, .sources = std::move(sources)});
                         }
                     }
                     return add_targets(layout, std::move(found));
                 })
                 .and_then([&] { return apply_specs(layout, m, Target::Kind::Bin, m.bins); })
                 .and_then([&] { return apply_specs(layout, m, Target::Kind::Example, m.examples); })
                 .and_then([&] { return apply_specs(layout, m, Target::Kind::Bench, m.benches); })
                 .and_then([&] { return apply_specs(layout, m, Target::Kind::Fuzz, m.fuzz_targets); })
                 .and_then([&] { return apply_test_frameworks(layout, m); });
    if (!result) {
        return forward_error(result);
    }
    require_gpu_features(layout, m);
    std::ranges::sort(layout.targets, [](const Target& a, const Target& b) {
        return std::pair{a.kind, a.name} < std::pair{b.kind, b.name};
    });
    if (auto checked = check_resource_targets(layout, m); !checked) {
        return forward_error(checked);
    }
    auto resources = expand_resources(m);
    if (!resources) {
        return forward_error(resources);
    }
    layout.resources = std::move(*resources);
    auto optional_modules = expand_module_units(m);
    if (!optional_modules) {
        return forward_error(optional_modules);
    }
    layout.optional_module_units = std::move(*optional_modules);
    return layout;
}

void add_optional_module_units(PackageLayout& layout, const Manifest& manifest,
                               const std::vector<std::string>& features) {
    if (!manifest.lib_modules || layout.optional_module_units.empty() ||
        !std::ranges::all_of(manifest.lib_modules->required_features,
                             [&](const std::string& f) { return std::ranges::contains(features, f); })) {
        return;
    }
    for (const auto& unit : layout.optional_module_units) {
        if (!std::ranges::contains(layout.module_units, unit)) {
            layout.module_units.push_back(unit);
        }
    }
    layout.uses_cxx = true;
}

std::vector<path> module_base_dirs(const PackageLayout& layout, const path& root) {
    const auto src = root / "src";
    std::vector<path> dirs;
    for (const auto& unit : layout.module_units) {
        const auto relative = unit.lexically_relative(src);
        auto dir = !relative.empty() && *relative.begin() != ".." ? src : unit.parent_path();
        if (!std::ranges::contains(dirs, dir)) {
            dirs.push_back(std::move(dir));
        }
    }
    const auto inside = [](const path& dir, const path& other) {
        const auto relative = dir.lexically_relative(other);
        return dir != other && !relative.empty() && *relative.begin() != "..";
    };
    std::erase_if(dirs, [&](const path& dir) {
        return std::ranges::any_of(dirs, [&](const path& other) { return inside(dir, other); });
    });
    std::ranges::sort(dirs);
    return dirs;
}

bool resource_applies(const ResourceSpec& spec, const Target& target) {
    return spec.targets.empty() ||
           std::ranges::contains(spec.targets, std::format("{}:{}", resource_kind(target.kind), target.name));
}

Result<std::vector<ResourceFile>> expand_resources(const Manifest& m) {
    std::vector<ResourceFile> out;
    for (std::size_t entry = 0; entry < m.resources.size(); ++entry) {
        const auto& spec = m.resources[entry];
        const path to = path{spec.to}.lexically_normal();
        for (const auto& glob : spec.files) {
            // The directory the destinations are relative to: everything before the first wildcard.
            path base;
            bool wildcard = false;
            for (const auto& part : path{glob}) {
                if (part.string().find_first_of("*?[") != std::string::npos) {
                    wildcard = true;
                    break;
                }
                base /= part;
            }
            if (!wildcard) {
                if (fs::is_regular_file(m.root / base)) {
                    base = base.parent_path();
                } else if (!fs::is_directory(m.root / base)) {
                    return fail("`[[resource]]` files `{}` matches nothing in `{}`; fix the path, or write a glob "
                                "such as `\"{}/**\"` if the files are generated later",
                                glob, m.root.string(), glob);
                }
            }
            auto files = fs::list_files(m.root / base, true);
            if (!files) {
                return forward_error(files);
            }
            for (const auto& file : *files) {
                const auto relative = file.lexically_relative(m.root).generic_string();
                if (relative.starts_with("target/") || relative.starts_with(".git/") ||
                    !fs::glob_match(glob, relative)) {
                    continue;
                }
                auto destination = (to / file.lexically_relative(m.root / base)).lexically_normal().generic_string();
                out.push_back({.source = file, .destination = std::move(destination), .entry = entry});
            }
        }
    }
    std::ranges::sort(out, [](const ResourceFile& a, const ResourceFile& b) {
        return std::tie(a.destination, a.entry, a.source) < std::tie(b.destination, b.entry, b.source);
    });
    // One file matched twice by an entry is one file; two files at one place for one program are an error.
    const auto same = [](const ResourceFile& a, const ResourceFile& b) {
        return a.destination == b.destination && a.source == b.source && a.entry == b.entry;
    };
    out.erase(std::ranges::unique(out, same).begin(), out.end());
    for (auto a = out.begin(); a != out.end(); ++a) {
        for (auto b = std::next(a); b != out.end() && b->destination == a->destination; ++b) {
            const auto& x = m.resources[a->entry].targets;
            const auto& y = m.resources[b->entry].targets;
            const bool overlap = x.empty() || y.empty() || std::ranges::any_of(x, [&](const std::string& t) {
                                     return std::ranges::contains(y, t);
                                 });
            if (a->entry == b->entry || overlap) {
                return fail("`[[resource]]` entries {} and {} both put a file at `{}` (`{}` and `{}`); change one "
                            "entry's `to`, or give them different `targets`",
                            a->entry + 1, b->entry + 1, a->destination,
                            a->source.lexically_relative(m.root).generic_string(),
                            b->source.lexically_relative(m.root).generic_string());
            }
        }
    }
    return out;
}

std::filesystem::path generated_dir(const path& target_dir, std::string_view package) {
    return target_dir / "cx" / "gen" / package_file_name(package);
}

void add_generated_sources(PackageLayout& layout, const Manifest& manifest, const path& gen_dir) {
    for (const auto& generator : manifest.generators) {
        for (const auto& output : generator.outputs) {
            const auto file = (gen_dir / output).lexically_normal();
            if (is_source(file) && !std::ranges::contains(layout.library_sources, file)) {
                layout.library_sources.push_back(file);
                note_language(layout, file);
            }
        }
    }
    // What the build script added (build_script.hpp), checked to be sources when it ran.
    for (const auto& file : manifest.script.sources) {
        if (!std::ranges::contains(layout.library_sources, file)) {
            layout.library_sources.push_back(file);
            note_language(layout, file);
        }
    }
}

bool is_source_file(const path& file) { return is_source(file); }

std::optional<GpuLanguage> gpu_language(const path& file) { return gpu_language_of(file); }

std::vector<std::string> gpu_languages(const PackageLayout& layout) {
    std::vector<std::string> out;
    if (layout.uses_cuda) {
        out.emplace_back("cuda");
    }
    if (layout.uses_hip) {
        out.emplace_back("hip");
    }
    return out;
}

void drop_disabled_gpu_sources(PackageLayout& layout, const Manifest& manifest,
                               const std::vector<std::string>& features) {
    for (const auto language : {GpuLanguage::Cuda, GpuLanguage::Hip}) {
        const auto& settings = gpu_settings(manifest, language);
        if (!settings || std::ranges::all_of(settings->required_features, [&](const std::string& f) {
                return std::ranges::contains(features, f);
            })) {
            continue;
        }
        std::erase_if(layout.library_sources, [&](const path& p) { return gpu_language_of(p) == language; });
        (language == GpuLanguage::Cuda ? layout.uses_cuda : layout.uses_hip) = false;
    }
}

std::string_view executable_suffix() {
#ifdef _WIN32
    return ".exe";
#else
    return "";
#endif
}

path executable_path(const path& output_dir, const Target& target) {
    auto dir = output_dir;
    switch (target.kind) {
    case Target::Kind::Example: dir /= "examples"; break;
    case Target::Kind::Bench: dir /= "benches"; break;
    case Target::Kind::Fuzz: dir /= "fuzz"; break;
    case Target::Kind::Bin:
    case Target::Kind::Test: break;
    }
    const auto file = dir / (target.name + std::string{executable_suffix()});
    // WebAssembly targets name programs `.js` (Emscripten, run by Node) or `.wasm` (WASI), MinGW's `.exe`.
    if (!fs::exists(file)) {
        for (std::string_view suffix : {".js", ".wasm", ".exe"}) {
            if (auto other = dir / (target.name + std::string{suffix}); fs::exists(other)) {
                return other;
            }
        }
    }
    return file;
}

bool features_enabled(const Target& target, const std::vector<std::string>& enabled) {
    return std::ranges::all_of(target.required_features,
                               [&](const std::string& f) { return std::ranges::contains(enabled, f); });
}

} // namespace cx

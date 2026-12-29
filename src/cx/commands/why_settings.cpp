/**
 * @file why_settings.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Explaining a build's defines, flags and compilers by the settings they come from.
 *
 * The explanations mirror what `buildsys/cmake_gen` emits: a change to where a define or flag
 * comes from there changes the matching explanation here.
 */
#include "cx/commands/why_settings.hpp"

#include "cx/buildsys/cmake_gen.hpp"
#include "cx/commands/tree.hpp"
#include "cx/formats/toml.hpp"
#include "cx/support/fs.hpp"
#include "cx/support/process.hpp"
#include "cx/support/term.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <format>
#include <functional>
#include <initializer_list>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace cx::why_settings {
namespace {

using std::filesystem::path;

constexpr std::string_view kEveryPackage = "every package (members and dependencies)";

/// The lines of keys in TOML files, each file parsed once; files are named relative to `base`.
class Locator {
public:
    explicit Locator(path base) : base_(std::move(base)) {}

    /// "cx.toml:41" for the line of `keys` in `file`; just the file's name when the key isn't there.
    std::string where(const path& file, std::initializer_list<std::string_view> keys) {
        const auto* value = find(file, keys);
        const auto name = display(file);
        return value != nullptr && value->line() > 0 ? std::format("{}:{}", name, value->line()) : name;
    }

    /// The value of `keys` in `file`, or nullptr.
    const toml::Value* find(const path& file, std::initializer_list<std::string_view> keys) {
        auto [it, added] = docs_.try_emplace(file);
        if (added) {
            if (auto parsed = toml::parse_file(file)) {
                it->second = std::move(*parsed);
            }
        }
        return it->second ? toml::find_path(*it->second, keys) : nullptr;
    }

    /// `file` relative to the project when it's inside, else as it is.
    [[nodiscard]] std::string display(const path& file) const {
        const auto relative = file.lexically_relative(base_);
        if (!relative.empty() && *relative.begin() != "..") {
            return relative.generic_string();
        }
        return file.generic_string();
    }

private:
    path base_;
    std::map<path, std::optional<toml::Table>> docs_;
};

std::string list(const std::vector<std::string>& items) {
    std::string out = "[";
    for (const auto& item : items) {
        out += (out.size() == 1 ? "" : ", ") + toml::quote(item);
    }
    return out + "]";
}

std::string join(const std::vector<std::string>& items, std::string_view separator = ", ") {
    std::string out;
    for (const auto& item : items) {
        out += (out.empty() ? "" : std::string{separator}) + item;
    }
    return out;
}

std::string backticked(const std::vector<std::string>& names) {
    std::vector<std::string> quoted;
    for (const auto& name : names) {
        quoted.push_back(std::format("`{}`", name));
    }
    return join(quoted);
}

/// The members: the packages built like the root (profiles, lints, programs).
std::vector<std::string> members(const Resolution& res) {
    return res.root.is_workspace_resolution() ? res.root.workspace_members : std::vector<std::string>{res.root.name};
}

/// The manifest of a package of the build, the root included; nullptr for non-cx packages.
const Manifest* manifest_of(const Resolution& res, std::string_view name) {
    if (!res.root.is_workspace_resolution() && name == res.root.name) {
        return &res.root;
    }
    const auto* pkg = res.find(name);
    return pkg != nullptr && pkg->manifest ? &*pkg->manifest : nullptr;
}

/// Every cx package of the build: the root (unless it is a workspace's), then the others in dependency order.
std::vector<std::string> native_packages(const Resolution& res) {
    std::vector<std::string> out;
    if (!res.root.is_workspace_resolution()) {
        out.push_back(res.root.name);
    }
    for (const auto& pkg : res.packages) {
        if (pkg.kind == ResolvedPackage::Kind::Native && pkg.manifest && pkg.name != res.root.name) {
            out.push_back(pkg.name);
        }
    }
    return out;
}

const std::vector<std::string>& features_of(const Resolution& res, std::string_view name) {
    if (!res.root.is_workspace_resolution() && name == res.root.name) {
        return res.root_features;
    }
    static const std::vector<std::string> kNone;
    const auto* pkg = res.find(name);
    return pkg != nullptr ? pkg->features : kNone;
}

/// The packages that use `name`'s library, directly or not: what its PUBLIC settings reach.
std::vector<std::string> users_of(const Resolution& res, const std::string& name) {
    std::map<std::string, std::vector<std::string>> needs; // package -> its dependencies
    if (!res.root.is_workspace_resolution()) {
        auto& root = needs[res.root.name];
        root = res.root_dependencies;
        root.insert(root.end(), res.root_dev_dependencies.begin(), res.root_dev_dependencies.end());
    }
    for (const auto& pkg : res.packages) {
        needs[pkg.name] = pkg.dependencies;
        if (pkg.manifest) {
            for (const auto& dev : pkg.manifest->dev_dependencies) {
                needs[pkg.name].push_back(dev.name);
            }
        }
    }
    std::set<std::string> reached{name};
    for (bool grew = true; grew;) {
        grew = false;
        for (const auto& [package, deps] : needs) {
            if (!reached.contains(package) &&
                std::ranges::any_of(deps, [&](const std::string& d) { return reached.contains(d); })) {
                reached.insert(package);
                grew = true;
            }
        }
    }
    reached.erase(name);
    return {reached.begin(), reached.end()};
}

/// The profile chain from the selected profile down to `debug` or `release`, most derived first.
std::vector<std::string> chain_of(const Manifest& root, const std::string& name) {
    std::vector<std::string> chain{name};
    while (chain.back() != "debug" && chain.back() != "release" && chain.size() < 64) {
        const auto it = root.profiles.find(chain.back());
        std::optional<std::string> next;
        if (it != root.profiles.end() && it->second.inherits) {
            next = *it->second.inherits;
        } else if (chain.back() == "coverage" || chain.back() == "fuzz") {
            next = "debug";
        }
        if (!next || std::ranges::contains(chain, *next)) {
            break;
        }
        chain.push_back(*next);
    }
    return chain;
}

/// The built-in profiles' own settings (a `[profile.<name>]` of the same name is applied over them).
std::optional<ProfileSpec> builtin_spec(std::string_view name) {
    if (name != "fuzz") {
        return std::nullopt;
    }
    ProfileSpec spec;
    spec.opt_level = "1";
    spec.sanitizers = std::vector<std::string>{"address", "undefined"};
    return spec;
}

/// What explains a profile's setting: the chain from the setting's profile up to the selected one.
class Profiles {
public:
    Profiles(const Resolution& res, const Profile& profile, Locator& locator)
        : root_(res.root), chain_(chain_of(res.root, profile.name)), locator_(locator) {}

    [[nodiscard]] const std::vector<std::string>& chain() const { return chain_; }

    /// "inherited by [profile.<x>] inherits = ..." for every profile between chain_[from] and the selected one.
    void add_inherits(std::vector<Step>& steps, std::size_t from) {
        for (std::size_t i = from; i > 0; --i) {
            const auto& child = chain_[i - 1];
            const auto& parent = chain_[i];
            if (const auto it = root_.profiles.find(child); it != root_.profiles.end() && it->second.inherits) {
                steps.push_back({.relation = "inherited by",
                                 .text = std::format("[profile.{}] inherits = {}", child, toml::quote(parent)),
                                 .location = locator_.where(root_.manifest_path(), {"profile", child, "inherits"})});
            } else {
                steps.push_back({.relation = "inherited by",
                                 .text = std::format("profile `{}`, which builds on `{}`", child, parent),
                                 .location = "built in"});
            }
        }
    }

    /// The steps for the most derived profile that sets `key` (`get` reads it from a spec), or nullopt.
    template <typename Get>
    std::optional<std::vector<Step>> setting(std::string_view key, Get get) {
        // Applied from the base up, a profile's section over its built-in settings: the last one wins.
        std::optional<std::vector<Step>> found;
        for (std::size_t i = chain_.size(); i-- > 0;) {
            const auto& name = chain_[i];
            if (const auto builtin = builtin_spec(name); builtin && get(*builtin)) {
                found = std::vector<Step>{{.relation = "set by",
                                           .text = std::format("the built-in profile `{}`", name),
                                           .location = "built in"}};
                add_inherits(*found, i);
            }
            if (const auto it = root_.profiles.find(name); it != root_.profiles.end() && get(it->second)) {
                found = std::vector<Step>{{.relation = "set by",
                                           .text = std::format("[profile.{}] {}", name, *get(it->second)),
                                           .location = locator_.where(root_.manifest_path(), {"profile", name, key})}};
                add_inherits(*found, i);
            }
        }
        return found;
    }

    /// One explanation per profile in the chain whose list `key` (`defines`, `flags`, `link-flags`) has `item`.
    template <typename Get>
    void add_list(std::vector<Explanation>& out, std::string_view key, Get get, const std::string& applies_to,
                  const std::vector<std::string>& packages, std::optional<Language> language = std::nullopt) {
        for (std::size_t i = chain_.size(); i-- > 0;) {
            const auto it = root_.profiles.find(chain_[i]);
            if (it == root_.profiles.end()) {
                continue;
            }
            const auto& items = get(it->second);
            for (const auto& item : items) {
                Explanation e{
                    .subject = item, .steps = {}, .applies_to = applies_to, .packages = packages, .language = language};
                e.steps.push_back({.relation = "set by",
                                   .text = std::format("[profile.{}] {} = {}", chain_[i], key, list(items)),
                                   .location = locator_.where(root_.manifest_path(), {"profile", chain_[i], key})});
                add_inherits(e.steps, i);
                out.push_back(std::move(e));
            }
        }
    }

    /// "chosen by profile `release` (built in)", then the profiles built on it.
    std::vector<Step> base_steps() {
        std::vector<Step> steps{
            {.relation = "chosen by", .text = std::format("profile `{}`", chain_.back()), .location = "built in"}};
        add_inherits(steps, chain_.size() - 1);
        return steps;
    }

private:
    const Manifest& root_;
    std::vector<std::string> chain_;
    Locator& locator_;
};

std::string members_text(const Resolution& res) {
    const auto names = members(res);
    return std::format("the members' own code ({})", backticked(names));
}

std::string public_text(const Resolution& res, const std::string& name, std::vector<std::string>& packages) {
    const auto users = users_of(res, name);
    packages = users;
    packages.push_back(name);
    std::ranges::sort(packages);
    return users.empty() ? std::format("`{}`", name)
                         : std::format("`{}` and what uses its library ({})", name, backticked(users));
}

/// The language standard's flag as CMake writes it for GCC and Clang: C++ without extensions, C with.
std::string standard_flag(Language language, int standard) {
    return language == Language::C ? std::format("-std=gnu{}", standard) : std::format("-std=c++{}", standard);
}

std::string first_line(std::string text) {
    if (const auto end = text.find_first_of("\r\n"); end != std::string::npos) {
        text.resize(end);
    }
    return text;
}

/// The configuration file (highest precedence first) that sets `keys`, and its location text.
std::optional<std::string> config_location(const config::Config& config, Locator& locator,
                                           std::initializer_list<std::string_view> keys) {
    for (auto it = config.files.rbegin(); it != config.files.rend(); ++it) {
        if (locator.find(*it, keys) != nullptr) {
            return locator.where(*it, keys);
        }
    }
    return std::nullopt;
}

} // namespace

bool matches(std::string_view subject, std::string_view query, bool define) {
    if (subject == query) {
        return true;
    }
    if (define) {
        return query.find('=') == std::string_view::npos && subject.starts_with(query) &&
               subject.size() > query.size() && subject[query.size()] == '=';
    }
    // `-fsanitize=address` in `-fsanitize=address,undefined`: every value asked for is in the list.
    const auto subject_eq = subject.find('=');
    const auto query_eq = query.find('=');
    if (subject_eq != std::string_view::npos && query_eq != std::string_view::npos &&
        subject.substr(0, subject_eq) == query.substr(0, query_eq)) {
        std::vector<std::string_view> have;
        for (auto rest = subject.substr(subject_eq + 1);;) {
            const auto comma = rest.find(',');
            have.push_back(rest.substr(0, comma));
            if (comma == std::string_view::npos) {
                break;
            }
            rest.remove_prefix(comma + 1);
        }
        for (auto rest = query.substr(query_eq + 1);;) {
            const auto comma = rest.find(',');
            if (!std::ranges::contains(have, rest.substr(0, comma))) {
                return false;
            }
            if (comma == std::string_view::npos) {
                return true;
            }
            rest.remove_prefix(comma + 1);
        }
    }
    return query_eq == std::string_view::npos && subject.starts_with(query);
}

namespace {

/// `[build]`'s own values: the build script's (Manifest::script), appended last, left out.
std::vector<std::string> own_values(const std::vector<std::string>& all, const std::vector<std::string>& added) {
    return {all.begin(), all.end() - static_cast<std::ptrdiff_t>(std::min(added.size(), all.size()))};
}

/// The step that names a package's build script as a setting's origin.
Step script_step(const Manifest& m, std::string_view name) {
    return {.relation = "set by",
            .text = std::format("the build script `{}` of `{}`", m.script.script.filename().string(), name),
            .location = m.script.result.string()};
}

} // namespace

std::vector<Explanation> all_defines(const Context& context) {
    const auto& res = context.resolution;
    Locator locator{res.root.root};
    Profiles profiles{res, context.profile, locator};
    std::vector<Explanation> out;
    if (context.profile.optimized_base) {
        Explanation e{
            .subject = "NDEBUG", .steps = {}, .applies_to = std::string{kEveryPackage}, .every_package = true};
        e.steps.push_back({.relation = "set by",
                           .text = "CMake's default flags for the Release build type (CMAKE_CXX_FLAGS_RELEASE, "
                                   "CMAKE_C_FLAGS_RELEASE)"});
        const auto base = profiles.base_steps();
        e.steps.insert(e.steps.end(), base.begin(), base.end());
        out.push_back(std::move(e));
    }
    const auto member_names = members(res);
    profiles.add_list(
        out, "defines", [](const ProfileSpec& s) -> const std::vector<std::string>& { return s.defines; },
        members_text(res), member_names);
    for (const auto& name : native_packages(res)) {
        const auto* m = manifest_of(res, name);
        if (m == nullptr) {
            continue;
        }
        const auto defines = own_values(m->build.defines, m->script.defines);
        for (const auto& define : defines) {
            out.push_back({.subject = define,
                           .steps = {{.relation = "set by",
                                      .text = std::format("[build] defines = {} of `{}`", list(defines), name),
                                      .location = locator.where(m->manifest_path(), {"build", "defines"})}},
                           .applies_to = std::format("the sources of `{}` (not what uses it)", name),
                           .packages = {name}});
        }
        for (const auto& define : m->script.defines) {
            out.push_back({.subject = define,
                           .steps = {script_step(*m, name)},
                           .applies_to = std::format("the sources of `{}` (not what uses it)", name),
                           .packages = {name}});
        }
        const auto layout = context.layouts.find(name);
        const bool has_library = layout != context.layouts.end() && layout->second.has_library();
        for (const auto& feature : features_of(res, name)) {
            Explanation e{.subject = feature_macro(name, feature) + "=1"};
            e.steps.push_back({.relation = "set by",
                               .text = std::format("feature `{}` of `{}`", feature, name),
                               .location = m->features.contains(feature)
                                               ? locator.where(m->manifest_path(), {"features", feature})
                                               : std::string{}});
            for (const auto& reason : tree::enabled_by(res, name, feature)) {
                e.steps.push_back({.relation = "enabled by", .text = reason});
            }
            e.applies_to = has_library ? public_text(res, name, e.packages) : std::format("the programs of `{}`", name);
            if (!has_library) {
                e.packages = {name};
            }
            out.push_back(std::move(e));
        }
        if (layout != context.layouts.end() && layout->second.compiles_library()) {
            const bool member = std::ranges::contains(member_names, name);
            if (!member || m->library_kind != LibraryKind::Shared) {
                Explanation e{.subject = std::format("{}_STATIC_DEFINE", [&] {
                                  auto id = to_identifier(name);
                                  std::ranges::transform(id, id.begin(), [](char c) {
                                      return c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c;
                                  });
                                  return id;
                              }())};
                e.steps.push_back(
                    {.relation = "set by",
                     .text = std::format("cx, because `{}`'s library is static (its export header `{}/export.{}` "
                                         "reads it)",
                                         name, name, m->language == Language::C ? "h" : "hpp"),
                     .location = "built in"});
                e.applies_to = public_text(res, name, e.packages);
                out.push_back(std::move(e));
            }
        }
    }
    return out;
}

std::vector<Explanation> all_flags(const Context& context) {
    const auto& res = context.resolution;
    const auto& profile = context.profile;
    Locator locator{res.root.root};
    Profiles profiles{res, profile, locator};
    const auto member_names = members(res);
    const auto members_applies = members_text(res);
    std::vector<Explanation> out;
    const auto every = [&](std::string subject, std::vector<Step> steps) {
        out.push_back({.subject = std::move(subject),
                       .steps = std::move(steps),
                       .applies_to = std::string{kEveryPackage},
                       .every_package = true});
    };
    const auto for_members = [&](std::string subject, std::vector<Step> steps) {
        out.push_back({.subject = std::move(subject),
                       .steps = std::move(steps),
                       .applies_to = members_applies,
                       .packages = member_names});
    };
    const auto cmake_default = [&](std::string_view what) {
        auto steps = std::vector<Step>{{.relation = "set by",
                                        .text = std::format("CMake's default flags for the {} build type ({})",
                                                            profile.cmake_build_type(), what)}};
        const auto base = profiles.base_steps();
        steps.insert(steps.end(), base.begin(), base.end());
        return steps;
    };

    // Optimization and debug info: CMake's build type, unless the profile changes them for the members.
    if (profile.overrides_opt_level()) {
        if (auto steps = profiles.setting("opt-level", [](const ProfileSpec& s) -> std::optional<std::string> {
                if (!s.opt_level) {
                    return std::nullopt;
                }
                return std::format("opt-level = {}", toml::quote(*s.opt_level));
            })) {
            for_members("-O" + profile.opt_level, std::move(*steps));
        }
    }
    if (profile.optimized_base) {
        every("-O3", cmake_default("CMAKE_CXX_FLAGS_RELEASE"));
    }
    if (!profile.optimized_base) {
        every("-g", cmake_default("CMAKE_CXX_FLAGS_DEBUG"));
    }
    if (profile.overrides_debug()) {
        if (auto steps = profiles.setting("debug", [](const ProfileSpec& s) -> std::optional<std::string> {
                if (!s.debug) {
                    return std::nullopt;
                }
                return std::format("debug = {}", *s.debug ? "true" : "false");
            })) {
            for_members(profile.debug ? "-g" : "-g0", std::move(*steps));
        }
    }
    if (!profile.sanitizers.empty()) {
        auto steps = profiles.setting("sanitizers", [](const ProfileSpec& s) -> std::optional<std::string> {
            if (!s.sanitizers) {
                return std::nullopt;
            }
            return std::format("sanitizers = {}", list(*s.sanitizers));
        });
        if (steps) {
            every(std::format("-fsanitize={}", join(profile.sanitizers, ",")), *steps);
            every("-fno-omit-frame-pointer", *steps);
        }
    }
    if (profile.lto) {
        if (auto steps = profiles.setting("lto", [](const ProfileSpec& s) -> std::optional<std::string> {
                if (!s.lto) {
                    return std::nullopt;
                }
                return std::format("lto = {}", *s.lto ? "true" : "false");
            })) {
            steps->push_back({.relation = "through",
                              .text = "CMake's INTERPROCEDURAL_OPTIMIZATION (the exact flag depends on the compiler)"});
            every("-flto", std::move(*steps));
        }
    }
    const auto built_on = [&](std::string_view base) {
        const auto& chain = profiles.chain();
        const auto at = std::ranges::find(chain, base);
        std::vector<Step> steps{
            {.relation = "set by", .text = std::format("profile `{}`", base), .location = "built in"}};
        profiles.add_inherits(steps, static_cast<std::size_t>(at - chain.begin()));
        return steps;
    };
    if (profile.coverage) {
        for (const auto* flag : {"--coverage", "-fprofile-instr-generate", "-fcoverage-mapping"}) {
            auto steps = built_on("coverage");
            steps.push_back({.relation = "through",
                             .text = std::string{flag} == "--coverage" ? "GCC's instrumentation"
                                                                       : "Clang's source-based coverage"});
            for_members(flag, std::move(steps));
        }
    }
    if (profile.fuzz) {
        every("-fsanitize=fuzzer-no-link", built_on("fuzz"));
    }
    if (profile.reproducible) {
        if (auto steps = profiles.setting("reproducible", [](const ProfileSpec& s) -> std::optional<std::string> {
                if (!s.reproducible) {
                    return std::nullopt;
                }
                return std::format("reproducible = {}", *s.reproducible ? "true" : "false");
            })) {
            every("-ffile-prefix-map=", *steps);
            for_members("-Wdate-time", std::move(*steps));
        }
    }
    profiles.add_list(
        out, "flags", [](const ProfileSpec& s) -> const std::vector<std::string>& { return s.flags; }, members_applies,
        member_names);
    profiles.add_list(
        out, "c-flags", [](const ProfileSpec& s) -> const std::vector<std::string>& { return s.c_flags; },
        std::format("the C sources of {}", members_applies), member_names, Language::C);
    profiles.add_list(
        out, "cxx-flags", [](const ProfileSpec& s) -> const std::vector<std::string>& { return s.cxx_flags; },
        std::format("the C++ sources of {}", members_applies), member_names, Language::Cxx);
    profiles.add_list(
        out, "link-flags", [](const ProfileSpec& s) -> const std::vector<std::string>& { return s.link_flags; },
        members_applies, member_names);

    for (const auto& name : native_packages(res)) {
        const auto* m = manifest_of(res, name);
        if (m == nullptr) {
            continue;
        }
        const auto layout = context.layouts.find(name);
        const bool compiled = layout != context.layouts.end() && layout->second.compiles_library();
        const bool member = std::ranges::contains(member_names, name);
        {
            Explanation e{.subject = standard_flag(m->language, m->standard),
                          .steps = {},
                          .applies_to = {},
                          .packages = {name},
                          .language = m->language};
            const auto* written = locator.find(m->manifest_path(), {"package", "standard"});
            if (m->standard_profile) {
                const auto root = context.resolution.root.manifest_path();
                const std::string_view section = *m->standard_profile;
                e.steps.push_back(
                    {.relation = "set by",
                     .text = std::format("profile.{}.standard = {}", section, m->standard),
                     .location = locator.where(root, {"profile", section, "standard"})});
                e.steps.push_back({.relation = "instead of",
                                   .text = written != nullptr
                                               ? std::format("package.standard of `{}`", name)
                                               : std::format("the default standard of `{}`", name)});
            } else {
                e.steps.push_back(
                {.relation = "set by",
                 .text = written != nullptr ? std::format("package.standard = {} of `{}`", m->standard, name)
                                            : std::format("the default standard of `{}` ({} {})", name,
                                                          m->language == Language::C ? "C" : "C++", m->standard),
                 .location =
                     written != nullptr ? locator.where(m->manifest_path(), {"package", "standard"}) : std::string{}});
            }
            e.steps.push_back({.relation = "through",
                               .text = "CMake's compile features, which add it only when the compiler's default is "
                                       "older"});
            e.applies_to =
                m->interface_standard
                    ? std::format("the sources of `{}` (what uses its library gets its `interface-standard`)", name)
                    : std::format("the sources of `{}`; what uses its library gets at least this standard", name);
            const auto through = e.steps.back();
            out.push_back(std::move(e));
            if (m->interface_standard) {
                auto users = users_of(res, name);
                std::erase(users, name); // its own sources compile with `standard`
                out.push_back(
                    {.subject = standard_flag(m->language, *m->interface_standard),
                     .steps = {{.relation = "set by",
                                .text = std::format("package.interface-standard = {} of `{}`", *m->interface_standard,
                                                    name),
                                .location = locator.where(m->manifest_path(), {"package", "interface-standard"})},
                               through},
                     .applies_to = std::format("what uses the library of `{}`, as the oldest standard", name),
                     .packages = std::move(users),
                     .language = m->language});
            }
            if (m->c_standard) {
                out.push_back({.subject = standard_flag(Language::C, *m->c_standard),
                               .steps = {{.relation = "set by",
                                          .text = std::format("package.c-standard = {} of `{}`", *m->c_standard, name),
                                          .location = locator.where(m->manifest_path(), {"package", "c-standard"})}},
                               .applies_to = std::format("the C sources of `{}` (not what uses it)", name),
                               .packages = {name},
                               .language = Language::C});
            }
        }
        if (compiled) {
            out.push_back({.subject = "-fPIC",
                           .steps = {{.relation = "set by",
                                      .text = "cx, which builds every library as position-independent code "
                                              "(POSITION_INDEPENDENT_CODE)",
                                      .location = "built in"}},
                           .applies_to = std::format("the library of `{}`", name),
                           .packages = {name}});
        }
        const auto flags = own_values(m->build.flags, m->script.flags);
        for (const auto& flag : flags) {
            out.push_back({.subject = flag,
                           .steps = {{.relation = "set by",
                                      .text = std::format("[build] flags = {} of `{}`", list(flags), name),
                                      .location = locator.where(m->manifest_path(), {"build", "flags"})}},
                           .applies_to = std::format("the sources of `{}` (not what uses it)", name),
                           .packages = {name}});
        }
        for (const auto& [key, which, language_flags] :
             {std::tuple{std::string_view{"c-flags"}, std::string_view{"C"}, std::cref(m->build.c_flags)},
              std::tuple{std::string_view{"cxx-flags"}, std::string_view{"C++"}, std::cref(m->build.cxx_flags)}}) {
            for (const auto& flag : language_flags.get()) {
                out.push_back(
                    {.subject = flag,
                     .steps = {{.relation = "set by",
                                .text = std::format("[build] {} = {} of `{}`", key, list(language_flags.get()), name),
                                .location = locator.where(m->manifest_path(), {"build", key})}},
                     .applies_to = std::format("the {} sources of `{}` (not what uses it)", which, name),
                     .packages = {name},
                     .language = which == "C" ? Language::C : Language::Cxx});
            }
        }
        for (const auto& flag : m->script.flags) {
            out.push_back({.subject = flag,
                           .steps = {script_step(*m, name)},
                           .applies_to = std::format("the sources of `{}` (not what uses it)", name),
                           .packages = {name}});
        }
        const auto link_flags = own_values(m->build.link_flags, m->script.link_flags);
        for (const auto& flag : link_flags) {
            Explanation e{.subject = flag};
            e.steps.push_back({.relation = "set by",
                               .text = std::format("[build] link-flags = {} of `{}`", list(link_flags), name),
                               .location = locator.where(m->manifest_path(), {"build", "link-flags"})});
            e.applies_to = std::format("links of {}", public_text(res, name, e.packages));
            out.push_back(std::move(e));
        }
        for (const auto& flag : m->script.link_flags) {
            Explanation e{.subject = flag};
            e.steps.push_back(script_step(*m, name));
            e.applies_to = std::format("links of {}", public_text(res, name, e.packages));
            out.push_back(std::move(e));
        }
        if (!member) {
            continue;
        }
        // The members' warnings: `[lints]`, inherited ones, or the default set.
        const auto spec = effective_lints(*m);
        std::map<std::string, std::vector<std::string>> by_flag; // flag -> compilers
        for (const auto compiler : context.compilers) {
            const auto label = compiler == lints::Compiler::Gcc     ? "GCC"
                               : compiler == lints::Compiler::Clang ? "Clang"
                                                                    : "MSVC";
            for (const auto& flag : lints::flags(spec, compiler, m->language == Language::Cxx)) {
                auto& compilers = by_flag[flag];
                if (!std::ranges::contains(compilers, label)) {
                    compilers.emplace_back(label);
                }
            }
        }
        std::vector<Step> origin;
        if (const auto* inherited = locator.find(m->manifest_path(), {"lints", "workspace"});
            inherited != nullptr && inherited->is_bool() && inherited->as_bool()) {
            origin.push_back({.relation = "set by",
                              .text = "[workspace.lints]",
                              .location = locator.where(res.root.manifest_path(), {"workspace", "lints"})});
            origin.push_back({.relation = "inherited by",
                              .text = std::format("lints.workspace = true of `{}`", name),
                              .location = locator.where(m->manifest_path(), {"lints", "workspace"})});
        } else if (m->lints) {
            origin.push_back(
                {.relation = "set by",
                 .text = std::format("[lints] of `{}` (level = {})", name, toml::quote(lints::to_string(spec.level))),
                 .location = locator.where(m->manifest_path(), {"lints"})});
        } else {
            const auto* warnings = locator.find(m->manifest_path(), {"build", "warnings"});
            origin.push_back({.relation = "set by",
                              .text = warnings != nullptr ? std::format("build.warnings = true of `{}`", name)
                                                          : std::format("cx's default warnings for `{}` (no [lints], "
                                                                        "and `build.warnings` isn't false)",
                                                                        name),
                              .location = warnings != nullptr ? locator.where(m->manifest_path(), {"build", "warnings"})
                                                              : std::string{"built in"}});
        }
        for (const auto& [flag, compilers] : by_flag) {
            auto steps = origin;
            steps.push_back({.relation = "for", .text = join(compilers, " and ")});
            out.push_back({.subject = flag,
                           .steps = std::move(steps),
                           .applies_to = std::format("the sources of `{}` (warnings never reach dependencies)", name),
                           .packages = {name}});
        }
        if (spec.deny_warnings || context.deny_warnings_flag) {
            std::vector<Step> steps;
            if (spec.deny_warnings) {
                steps.push_back({.relation = "set by",
                                 .text = std::format("deny-warnings = true in the lints of `{}`", name),
                                 .location = locator.where(m->manifest_path(), {"lints", "deny-warnings"})});
            } else {
                steps.push_back({.relation = "set by",
                                 .text = "`--deny-warnings` or CX_DENY_WARNINGS",
                                 .location = "command line"});
            }
            steps.push_back({.relation = "through", .text = "CMake's COMPILE_WARNING_AS_ERROR (MSVC: /WX)"});
            out.push_back({.subject = "-Werror",
                           .steps = std::move(steps),
                           .applies_to = std::format("the sources of `{}`", name),
                           .packages = {name}});
        }
    }
    return out;
}

std::vector<Explanation> explain_toolchain(const Manifest& root, const config::Config& config,
                                           const Toolchain& toolchain) {
    Locator locator{root.root};
    std::vector<Explanation> out;
    for (const bool cxx : {true, false}) {
        const auto& program = cxx ? toolchain.cxx : toolchain.cc;
        const auto& key = cxx ? toolchain.cxx_key : toolchain.cc_key;
        const std::string_view env = cxx ? "CXX" : "CC";
        const std::string_view field = cxx ? "cxx" : "cc";
        const auto label = cxx ? "C++ compiler" : "C compiler";
        Explanation e;
        std::optional<path> used = program;
        if (!used) {
            used = cxx ? default_cxx_compiler() : default_c_compiler();
        }
        std::string what = used ? used->generic_string() : std::string{"none found in PATH"};
        if (toolchain.managed && key == "toolchain.compiler") {
            what = std::format("{} {} (managed, `{}`)", compilers::name(toolchain.managed->family),
                               toolchain.managed->version, toolchain.managed->dir.generic_string());
        } else if (used) {
            if (auto probe =
                    process::run({used->string(), "--version"}, {.capture_stdout = true, .silence_stderr = true});
                probe && probe->ok()) {
                if (const auto version = first_line(probe->stdout_text); !version.empty()) {
                    what += std::format(" ({})", version);
                }
            }
        }
        e.subject = std::format("{}: {}", label, what);
        // What chose it, then what it overrode, highest precedence first.
        const auto in_manifest = locator.find(root.manifest_path(), {"toolchain", field}) != nullptr;
        const auto compiler_in_manifest = locator.find(root.manifest_path(), {"toolchain", "compiler"}) != nullptr;
        const auto in_config = config_location(config, locator, {"toolchain", field});
        const auto compiler_in_config = config_location(config, locator, {"toolchain", "compiler"});
        std::vector<Step> lower; // every setting below the one that won, highest first
        if (in_config) {
            lower.push_back({.relation = "overrides",
                             .text = std::format("toolchain.{} = {}", field,
                                                 toml::quote(cxx ? config.toolchain.cxx.value_or("")
                                                                 : config.toolchain.cc.value_or(""))),
                             .location = *in_config});
        }
        if (compiler_in_config && config.toolchain.compiler) {
            lower.push_back({.relation = "overrides",
                             .text = std::format("toolchain.compiler = {}", toml::quote(*config.toolchain.compiler)),
                             .location = *compiler_in_config});
        }
        if (in_manifest) {
            lower.push_back({.relation = "overrides",
                             .text = std::format(
                                 "toolchain.{} = {}", field,
                                 toml::quote(cxx ? root.toolchain.cxx.value_or("") : root.toolchain.cc.value_or(""))),
                             .location = locator.where(root.manifest_path(), {"toolchain", field})});
        }
        if (compiler_in_manifest && root.toolchain.compiler) {
            lower.push_back({.relation = "overrides",
                             .text = std::format("toolchain.compiler = {}", toml::quote(*root.toolchain.compiler)),
                             .location = locator.where(root.manifest_path(), {"toolchain", "compiler"})});
        }
        const auto drop = [&](std::string_view text_prefix, const std::string& location) {
            std::erase_if(lower, [&](const Step& s) {
                return s.text.starts_with(text_prefix) && (location.empty() || s.location == location);
            });
        };
        if (key == env) {
            const char* value = std::getenv(std::string{env}.c_str());
            e.steps.push_back({.relation = "chosen by",
                               .text = std::format("{}={}", env, value != nullptr ? value : ""),
                               .location = "environment"});
        } else if (key == "toolchain.compiler") {
            const bool from_config = compiler_in_config && config.toolchain.compiler;
            const auto location =
                from_config ? *compiler_in_config : locator.where(root.manifest_path(), {"toolchain", "compiler"});
            e.steps.push_back({.relation = "chosen by",
                               .text = std::format("toolchain.compiler = {}", toml::quote(toolchain.compiler.text())),
                               .location = location});
            drop("toolchain.compiler", location);
        } else if (key.starts_with("target.")) {
            const auto triple = toolchain.triple.value_or("");
            const auto location = config_location(config, locator, {"target", triple, field})
                                      .value_or(locator.where(root.manifest_path(), {"target", triple, field}));
            e.steps.push_back(
                {.relation = "chosen by",
                 .text = std::format("{} = {}", key, toml::quote(program ? program->generic_string() : "")),
                 .location = location});
        } else if (key == std::format("toolchain.{}", field)) {
            const auto location = in_config ? *in_config : locator.where(root.manifest_path(), {"toolchain", field});
            e.steps.push_back(
                {.relation = "chosen by",
                 .text = std::format(
                     "toolchain.{} = {}", field,
                     toml::quote(cxx ? (config.toolchain.cxx ? *config.toolchain.cxx : root.toolchain.cxx.value_or(""))
                                     : (config.toolchain.cc ? *config.toolchain.cc : root.toolchain.cc.value_or("")))),
                 .location = location});
            drop(std::format("toolchain.{}", field), location);
        } else if (key == "--target") {
            const auto triple = toolchain.triple.value_or("");
            e.steps.push_back({.relation = "chosen by",
                               .text = std::format("--target {0}, the first of {0}-{1} and {0}-{2} in PATH", triple,
                                                   cxx ? "g++" : "gcc", cxx ? "clang++" : "clang"),
                               .location = ""});
        } else {
#ifdef _WIN32
            const auto order = std::format("cx's default on Windows, the first of MSVC, clang-cl, {}",
                                           cxx ? "g++ and clang++" : "gcc and clang");
#else
            const auto order = std::format("CMake's default, the first of {} in PATH",
                                           cxx ? "c++, g++ and clang++" : "cc, gcc and clang");
#endif
            e.steps.push_back(
                {.relation = "chosen by",
                 .text = std::format("{} (nothing sets toolchain.{}, toolchain.compiler or {})", order, field, env),
                 .location = ""});
        }
        e.steps.insert(e.steps.end(), lower.begin(), lower.end());
        out.push_back(std::move(e));
    }
    return out;
}

Result<SourceAnswer> explain_source(const Context& context, const path& file,
                                    const std::optional<path>& compile_commands) {
    const auto& res = context.resolution;
    const auto wanted = file.lexically_normal();
    SourceAnswer answer;
    const auto members_list = members(res);
    // Members first: a path dependency's file is compiled by that package, not by the member that uses it.
    auto order = native_packages(res);
    std::ranges::stable_partition(order, [&](const std::string& n) { return std::ranges::contains(members_list, n); });
    for (const auto& name : order) {
        const auto layout = context.layouts.find(name);
        if (layout == context.layouts.end()) {
            continue;
        }
        const auto same = [&](const path& p) { return p.lexically_normal() == wanted; };
        if (std::ranges::any_of(layout->second.library_sources, same) ||
            std::ranges::any_of(layout->second.module_units, same)) {
            answer.target = std::format("the library of `{}` (CMake target `{}`)", name, library_target(name));
            answer.package = name;
            break;
        }
        for (const auto& t : layout->second.targets) {
            if (std::ranges::any_of(t.sources, same)) {
                answer.target = std::format("the {} `{}` of `{}` (CMake target `{}`)", to_string(t.kind), t.name, name,
                                            executable_target(name, t, members_list.size() > 1));
                answer.package = name;
                break;
            }
        }
        if (!answer.package.empty()) {
            break;
        }
    }
    if (answer.package.empty()) {
        return fail("no package of this build compiles `{}`; give a source file of a member or a dependency (library "
                    "sources in `src/`, programs, tests, examples, benches)",
                    file.generic_string());
    }
    for (auto&& e : all_defines(context)) {
        if (e.every_package || std::ranges::contains(e.packages, answer.package)) {
            answer.settings.push_back(std::move(e));
        }
    }
    const auto language = wanted.extension() == ".c" ? Language::C : Language::Cxx;
    for (auto&& e : all_flags(context)) {
        if ((!e.language || *e.language == language) &&
            (e.every_package || std::ranges::contains(e.packages, answer.package))) {
            answer.settings.push_back(std::move(e));
        }
    }
    if (compile_commands && fs::is_regular_file(*compile_commands)) {
        if (auto text = fs::read_file(*compile_commands)) {
            if (auto commands = json::parse(*text); commands && commands->as_array() != nullptr) {
                for (const auto& entry : *commands->as_array()) {
                    const auto* entry_file = entry.find("file");
                    if (entry_file == nullptr || entry_file->as_string() == nullptr ||
                        path{*entry_file->as_string()}.lexically_normal() != wanted) {
                        continue;
                    }
                    if (const auto* command = entry.find("command"); command != nullptr && command->as_string()) {
                        answer.command = *command->as_string();
                    } else if (const auto* arguments = entry.find("arguments");
                               arguments != nullptr && arguments->as_array() != nullptr) {
                        std::vector<std::string> words;
                        for (const auto& word : *arguments->as_array()) {
                            if (word.as_string() != nullptr) {
                                words.push_back(*word.as_string());
                            }
                        }
                        answer.command = join(words, " ");
                    }
                    break;
                }
            }
        }
    }
    return answer;
}

std::string format(const std::vector<Explanation>& explanations) {
    std::string out;
    for (const auto& e : explanations) {
        if (!out.empty()) {
            out += '\n';
        }
        out += term::paint(e.subject, term::Style::Bold, term::Stream::Out) + "\n";
        std::string indent = "  ";
        for (const auto& step : e.steps) {
            out += std::format("{}{} {}", indent, step.relation, step.text);
            if (!step.location.empty()) {
                out += "  " + term::paint(std::format("({})", step.location), term::Style::Dim, term::Stream::Out);
            }
            out += '\n';
            indent = "    ";
        }
        if (!e.applies_to.empty()) {
            out += std::format("  applies to: {}\n", e.applies_to);
        }
    }
    return out;
}

json::Value to_json(const std::vector<Explanation>& explanations) {
    json::Array settings;
    for (const auto& e : explanations) {
        json::Value item = json::Object{};
        item.set("subject", e.subject);
        json::Array chain;
        for (const auto& step : e.steps) {
            json::Value s = json::Object{};
            s.set("relation", step.relation);
            s.set("text", step.text);
            s.set("location", step.location.empty() ? json::Value{} : json::Value{step.location});
            chain.push_back(std::move(s));
        }
        item.set("chain", std::move(chain));
        item.set("applies_to", e.applies_to.empty() ? json::Value{} : json::Value{e.applies_to});
        item.set("every_package", e.every_package);
        item.set("packages", json::strings(e.packages));
        settings.push_back(std::move(item));
    }
    return settings;
}

} // namespace cx::why_settings

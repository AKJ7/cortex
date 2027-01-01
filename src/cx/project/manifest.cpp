/**
 * @file manifest.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Parsing and validating `cx.toml`.
 */
#include "cx/project/manifest.hpp"

#include "cx/buildsys/compilers.hpp"
#include "cx/buildsys/lints.hpp"
#include "cx/formats/spdx.hpp"
#include "cx/formats/toml.hpp"
#include "cx/formats/toml_schema.hpp"
#include "cx/project/cfg.hpp"
#include "cx/project/profile.hpp"
#include "cx/resolve/links.hpp"
#include "cx/support/fs.hpp"
#include "cx/support/term.hpp"
#include "cx/support/time.hpp"
#include "cx/support/version.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <ranges>
#include <system_error>

namespace cx {

std::string_view to_string(Language language) {
    return language == Language::C ? "c" : "c++";
}

std::string GitSource::ref() const {
    if (rev) {
        return *rev;
    }
    if (tag) {
        return "refs/tags/" + *tag;
    }
    if (branch) {
        return "refs/heads/" + *branch;
    }
    return "HEAD";
}

std::string GitSource::source_id() const {
    std::string id = "git+" + url;
    if (rev) {
        id += "?rev=" + *rev;
    } else if (tag) {
        id += "?tag=" + *tag;
    } else if (branch) {
        id += "?branch=" + *branch;
    }
    return id;
}

std::string to_string(const Author& author) {
    if (author.name && author.email) {
        return std::format("{} <{}>", *author.name, *author.email);
    }
    return author.name ? *author.name : std::format("<{}>", author.email.value_or(""));
}

Result<Author> parse_author(std::string_view text) {
    const auto trim = [](std::string_view s) {
        while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) {
            s.remove_prefix(1);
        }
        while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) {
            s.remove_suffix(1);
        }
        return s;
    };
    Author author;
    const auto open = text.find('<');
    if (open == std::string_view::npos) {
        if (const auto name = trim(text); !name.empty()) {
            author.name = std::string{name};
        }
    } else {
        const auto close = text.find('>', open);
        if (close == std::string_view::npos || !trim(text.substr(close + 1)).empty()) {
            return fail("`{}` is not of the form `Name <email>`", text);
        }
        if (const auto name = trim(text.substr(0, open)); !name.empty()) {
            author.name = std::string{name};
        }
        author.email = std::string{trim(text.substr(open + 1, close - open - 1))};
    }
    return check_author(author).transform([&] { return std::move(author); });
}

Result<void> check_author(const Author& author) {
    if (!author.name && !author.email) {
        return fail("an author needs a `name`, an `email`, or both");
    }
    if (author.name && (author.name->empty() || author.name->find_first_of("<>,") != std::string::npos)) {
        return fail("the author name `{}` must not be empty or contain `<`, `>` or `,`", *author.name);
    }
    if (author.email) {
        const auto& email = *author.email;
        const auto at = email.find('@');
        const bool valid = at != std::string::npos && at > 0 && at + 1 < email.size() &&
                           email.find('@', at + 1) == std::string::npos &&
                           email.find_first_of(" \t<>,") == std::string::npos;
        if (!valid) {
            return fail("`{}` is not an email address", email);
        }
    }
    return {};
}

std::string author_toml(const Author& author) {
    std::string out = "{ ";
    if (author.name) {
        out += "name = " + toml::quote(*author.name);
    }
    if (author.email) {
        out += std::string{author.name ? ", " : ""} + "email = " + toml::quote(*author.email);
    }
    return out + " }";
}

std::string_view to_string(BuildSystem build_system) {
    switch (build_system) {
    case BuildSystem::Auto: return "auto";
    case BuildSystem::CMake: return "cmake";
    case BuildSystem::Configure: return "configure";
    case BuildSystem::SCons: return "scons";
    }
    return "auto";
}

std::string_view to_string(LibraryKind kind) {
    switch (kind) {
    case LibraryKind::Static: return "static";
    case LibraryKind::Shared: return "shared";
    case LibraryKind::Both: return "both";
    }
    return "static";
}

bool is_valid_name(std::string_view name) {
    if (name.empty() || name.size() > 64) {
        return false;
    }
    const auto is_alpha = [](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); };
    if (!is_alpha(name.front())) {
        return false;
    }
    return std::ranges::all_of(name, [&](char c) {
        return is_alpha(c) || (c >= '0' && c <= '9') || c == '-' || c == '_';
    });
}

namespace {

/// Scopes nobody can have: they would read as cx's or the standard library's own packages.
bool is_reserved_scope(std::string_view scope) {
    std::string lowered{scope};
    std::ranges::transform(lowered, lowered.begin(),
                           [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; });
    return std::ranges::contains(std::array<std::string_view, 3>{"cx", "std", "cortex"}, lowered);
}

} // namespace

bool is_valid_package_name(std::string_view name) {
    const auto slash = name.find('/');
    if (slash == std::string_view::npos) {
        return is_valid_name(name);
    }
    const auto scope = name.substr(0, slash);
    return is_valid_name(scope) && is_valid_name(name.substr(slash + 1)) && !is_reserved_scope(scope);
}

std::string package_name_rule(std::string_view name) {
    if (const auto scope = package_scope(name); !scope.empty() && is_reserved_scope(scope)) {
        return std::format("the scope `{}` is reserved", scope);
    }
    return "use letters, digits, `-` and `_`, starting with a letter; a scoped name is `<scope>/<name>`";
}

std::string_view package_scope(std::string_view name) {
    const auto slash = name.find('/');
    return slash == std::string_view::npos ? std::string_view{} : name.substr(0, slash);
}

std::string_view package_base_name(std::string_view name) {
    const auto slash = name.find('/');
    return slash == std::string_view::npos ? name : name.substr(slash + 1);
}

std::string package_file_name(std::string_view name) {
    std::string out{name};
    std::ranges::replace(out, '/', '.');
    return out;
}

std::string library_alias(std::string_view name) {
    const auto scope = package_scope(name);
    return std::format("{}::{}", scope.empty() ? name : scope, package_base_name(name));
}

std::optional<std::pair<std::string_view, std::string_view>> split_package_item(std::string_view text) {
    const auto slash = text.substr(0, text.find('=')).rfind('/');
    if (slash == std::string_view::npos) {
        return std::nullopt;
    }
    return std::pair{text.substr(0, slash), text.substr(slash + 1)};
}

bool is_valid_feature_name(std::string_view name) {
    if (name.empty() || name.size() > 64) {
        return false;
    }
    const auto alnum = [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
    };
    return alnum(name.front()) &&
           std::ranges::all_of(name, [&](char c) { return alnum(c) || c == '-' || c == '_' || c == '+'; });
}

std::string to_identifier(std::string_view name) {
    std::string out{name};
    std::ranges::replace(out, '-', '_');
    std::ranges::replace(out, '/', '_');
    return out;
}

namespace {

using toml_schema::Field;
using toml_schema::Kind;
using toml_schema::TableView;

/** `key` names the value in messages: `package.standard`, or another key that holds a standard. */
Result<int> parse_standard(const toml::Value& value, Language language, std::string_view key = "package.standard") {
    int standard = 0;
    if (value.is_integer()) {
        standard = static_cast<int>(value.as_integer());
    } else if (value.is_string()) {
        std::string_view text = value.as_string();
        for (std::string_view prefix : {"c++", "gnu++", "c", "gnu"}) {
            if (text.starts_with(prefix)) {
                text.remove_prefix(prefix.size());
                break;
            }
        }
        auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), standard);
        if (ec != std::errc{} || ptr != text.data() + text.size()) {
            return toml::fail_at(value, "not a language standard", "invalid `{}` value \"{}\"", key, value.as_string());
        }
    } else {
        return toml::fail_at(value, "expected a number or a string",
                             "`{}` must be a number like 23 or a string like \"c++23\"", key);
    }
    if (!is_known_standard(language, standard)) {
        return toml::fail_at(value, "not a supported standard", "unsupported {} standard {}; use {}",
                             to_string(language), standard,
                             language == Language::Cxx ? "98, 11, 14, 17, 20, 23 or 26" : "90, 99, 11, 17 or 23");
    }
    return standard;
}

Result<Dependency> registry_dependency(const std::string& name, const std::string& requirement,
                                       std::optional<std::string> registry) {
    return VersionSet::parse_requirement(requirement)
        .transform_error([&](const Error& error) {
            return Error{
                std::format("dependency `{}`: {}; write a version such as \"1.2\", or a range such as \">=1.2, <3\"",
                            name, error.message()),
                error.kind()};
        })
        .transform([&](VersionSet versions) {
            Dependency dep;
            dep.name = name;
            dep.kind = Dependency::Kind::Registry;
            dep.registry = {.requirement = requirement, .versions = std::move(versions), .registry = std::move(registry)};
            return dep;
        });
}

Result<Dependency> parse_dependency_table(const std::string& name, const TableView& t,
                                          const std::filesystem::path& root) {
    const auto git = t.string("git");
    const auto path = t.string("path");
    const auto* system = t.get("system");
    const auto* vcpkg = t.get("vcpkg");
    const auto* conan = t.get("conan");
    const auto* xmake = t.get("xmake");
    const auto remote = t.string("remote");
    const auto build_system = t.string("build-system");
    const auto tag = t.string("tag");
    const auto branch = t.string("branch");
    const auto rev = t.string("rev");
    const auto version = t.string("version");
    const auto package = t.string("package");
    const auto registry = t.string("registry");
    const auto pkg_config = t.string("pkg-config");

    const int sources = (git ? 1 : 0) + (path ? 1 : 0) + (system != nullptr ? 1 : 0) + (vcpkg != nullptr ? 1 : 0) +
                        (conan != nullptr ? 1 : 0) + (xmake != nullptr ? 1 : 0);
    if (sources > 1) {
        return t.fail_at_each({"git", "path", "system", "vcpkg", "conan", "xmake"}, "keep one of these",
                              "dependency `{}` may specify only one of `git`, `path`, `system`, `vcpkg`, `conan` or "
                              "`xmake`; remove the others",
                              name);
    }
    if (remote && conan == nullptr) {
        return t.fail_at("remote", "needs `conan`",
                         "dependency `{}` sets `remote`, which is only valid with `conan` (a Conan remote); remove it, "
                         "or add `conan`",
                         name);
    }
    // `package` and `components` are for find_package(): system, vcpkg and Conan packages.
    const bool finds_package = system != nullptr || vcpkg != nullptr || conan != nullptr;
    if (sources == 0 && !version) {
        return fail("dependency `{0}` needs a source: `version` (registry), `git`, `path`, `system`, `vcpkg`, "
                    "`conan` or `xmake`, "
                    "e.g.\n"
                    "    {0} = \"1.0\"\n"
                    "    {0} = {{ git = \"https://...\", tag = \"...\" }}",
                    name);
    }
    if (!git && (tag || branch || rev)) {
        return t.fail_at_each(
            {"tag", "branch", "rev"}, "needs `git`",
            "dependency `{}` sets `tag`/`branch`/`rev` without `git`; add `git = \"<url>\"`, or remove them", name);
    }
    if ((tag ? 1 : 0) + (branch ? 1 : 0) + (rev ? 1 : 0) > 1) {
        return t.fail_at_each({"tag", "branch", "rev"}, "keep one of these",
                              "dependency `{}` may only specify one of `tag`, `branch` or `rev`; keep `tag` for a "
                              "release, `branch` to follow it, or `rev` for one commit",
                              name);
    }
    if (!finds_package && package) {
        return t.fail_at("package", "needs `system`, `vcpkg` or `conan`",
                         "dependency `{}` sets `package`, which is only valid with `system`, `vcpkg` or `conan`; "
                         "remove it, or add one of them",
                         name);
    }
    if (pkg_config) {
        if (system == nullptr) {
            return t.fail_at("pkg-config", "needs `system = true`",
                             "dependency `{0}` sets `pkg-config`, which is only valid with `system = true`, e.g.\n"
                             "    {0} = {{ system = true, pkg-config = \"{1}\" }}",
                             name, *pkg_config);
        }
        if (pkg_config->empty() || pkg_config->find_first_of(" \t<>=,") != std::string::npos) {
            return t.fail_at("pkg-config", "not a module name",
                             "`{}.pkg-config` must be a pkg-config module name, e.g. \"libpng16\" (versions go in "
                             "`version`)",
                             t.context());
        }
        if (!system->is_bool()) {
            return t.fail_at("system", "expected `true`",
                             "dependency `{}` sets `pkg-config`, so `system` must be `true` (the module name is in "
                             "`pkg-config`)",
                             name);
        }
        if (package || !t.strings("components").empty()) {
            return t.fail_at_each(
                {"package", "components"}, "not used with `pkg-config`",
                "dependency `{}` sets `pkg-config`, which doesn't take `package` or `components` (they are "
                "for find_package)",
                name);
        }
        if (version) {
            auto range = VersionSet::parse_requirement(*version);
            if (!range) {
                return t.fail_at("version", "not a version requirement",
                                 "dependency `{}`: {}; with `pkg-config`, `version` is a requirement like \"1.6\" or "
                                 "\">=4.10\"",
                                 name, range.error().message());
            }
            if (range->ranges().size() != 1) {
                return t.fail_at("version", "more than one range",
                                 "dependency `{}`: pkg-config can only check one range of versions, not `{}`", name,
                                 *version);
            }
        }
    }
    if (!package_scope(name).empty() && (finds_package || xmake != nullptr)) {
        return t.fail_at_each({"system", "vcpkg", "conan", "xmake"}, "not for a scoped package",
                              "dependency `{}` has a scope, which only cx packages have: registry, `git` and `path` "
                              "dependencies; use a plain name such as `{}`",
                              name, package_base_name(name));
    }
    if (!finds_package && !t.strings("components").empty()) {
        return t.fail_at("components", "needs `system`, `vcpkg` or `conan`",
                         "dependency `{}` sets `components`, which is only valid with `system`, `vcpkg` or `conan`; "
                         "remove it, or add one of them",
                         name);
    }
    std::optional<BuildSystem> chosen_build;
    if (build_system) {
        if (!git && !path) {
            return t.fail_at("build-system", "needs `git` or `path`",
                             "dependency `{}` sets `build-system`, which is only valid with `git` or `path`; remove "
                             "it, or add one of them",
                             name);
        }
        for (auto candidate : {BuildSystem::Auto, BuildSystem::CMake, BuildSystem::Configure, BuildSystem::SCons}) {
            if (to_string(candidate) == *build_system) {
                chosen_build = candidate;
            }
        }
        if (!chosen_build) {
            return std::unexpected(t.one_of("build-system", {"auto", "cmake", "configure", "scons"})(
                fail("`{}.build-system` must be \"auto\", \"cmake\", \"configure\" or \"scons\" (found \"{}\")",
                     t.context(), *build_system)
                    .error()));
        }
    }
    if ((!t.strings("libs").empty() || !t.strings("include-dirs").empty()) && !git && !path) {
        return t.fail_at_each({"libs", "include-dirs"}, "needs `git` or `path`",
                              "dependency `{}` sets `libs` or `include-dirs`, which are only valid for `git` or `path` "
                              "dependencies built with configure or SCons",
                              name);
    }
    if (sources != 0 && registry) {
        return t.fail_at("registry", "only for registry dependencies",
                         "dependency `{}` sets `registry`, which is only valid for registry dependencies; remove it, "
                         "or the other source",
                         name);
    }

    const auto links_name = t.string("links");
    if (links_name && !links::is_valid_name(*links_name)) {
        return t.fail_at("links", "not a library name",
                         "`{}.links` must name a native library, e.g. \"z\" for zlib (letters, digits, `.`, `_`, `+` "
                         "and `-`)",
                         t.context());
    }

    const auto finish = [&](Dependency dep) -> Dependency {
        dep.targets = t.strings("targets");
        dep.options = t.strings("options");
        dep.optional = t.boolean("optional").value_or(false);
        dep.features = t.strings("features");
        dep.default_features = t.boolean("default-features").value_or(true);
        dep.is_public = t.boolean("public");
        dep.libs = t.strings("libs");
        dep.include_dirs = t.strings("include-dirs");
        dep.build_system = chosen_build.value_or(BuildSystem::Auto);
        dep.license = t.string("license");
        dep.links = links_name;
        return dep;
    };

    if (sources == 0) {
        return registry_dependency(name, *version, registry)
            .transform_error(t.located("version", "not a version requirement"))
            .transform(finish);
    }

    Dependency dep;
    dep.name = name;
    if (git || path) {
        if (version) {
            auto provided = Version::parse(*version);
            if (!provided) {
                return t.fail_at("version", "not an exact version",
                                 "dependency `{}`: {}; with `git` or `path`, `version` is the exact version the source "
                                 "provides (e.g. \"1.2.3\")",
                                 name, provided.error().message());
            }
            dep.provided_version = std::move(*provided);
        }
        if (git) {
            dep.kind = Dependency::Kind::Git;
            dep.git = {.url = *git, .tag = tag, .branch = branch, .rev = rev};
            return finish(std::move(dep));
        }
        dep.kind = Dependency::Kind::Path;
        return fs::weakly_canonical(root / *path).transform([&](std::filesystem::path p) {
            dep.path.path = std::move(p);
            return finish(std::move(dep));
        });
    }
    if (conan != nullptr) {
        // `true` (any version, or `version`) or a reference whose version is written in it.
        dep.kind = Dependency::Kind::Conan;
        std::string text;
        if (conan->is_string() && !conan->as_string().empty()) {
            if (version) {
                return t.fail_at(
                    "version", "belongs in `conan`",
                    "dependency `{}`: the version goes in the Conan reference (`conan = \"{}/<version>\"`), "
                    "not in `version`",
                    name, conan->as_string().substr(0, conan->as_string().find('/')));
            }
            text = conan->as_string();
        } else if (conan->is_bool() && conan->as_bool()) {
            text = std::format("{}/{}", name, version ? *version : "[*]");
        } else {
            return t.fail_at("conan", "expected `true` or a reference",
                             "`{}.conan` must be `true` or a Conan reference like \"openssl/3.3.2\"", t.context());
        }
        auto reference = parse_conan_reference(text);
        if (!reference) {
            return t.fail_at("conan", "not a Conan reference", "`{}.conan`: {}", t.context(),
                             reference.error().message());
        }
        dep.conan = {.reference = std::move(*reference), .remote = remote};
        dep.system.package = package.value_or(name);
        dep.system.components = t.strings("components");
        return finish(std::move(dep));
    }
    if (xmake != nullptr) {
        dep.kind = Dependency::Kind::Xmake;
        std::string text;
        if (xmake->is_string() && !xmake->as_string().empty()) {
            text = xmake->as_string();
        } else if (xmake->is_bool() && xmake->as_bool()) {
            text = name;
        } else {
            return t.fail_at("xmake", "expected `true` or a package",
                             "`{}.xmake` must be `true` or an xrepo package like \"glfw 3.4\"", t.context());
        }
        auto spec = parse_xrepo_spec(text);
        if (!spec) {
            return t.fail_at("xmake", "not an xrepo package", "`{}.xmake`: {}", t.context(), spec.error().message());
        }
        if (version) {
            if (spec->version) {
                return t.fail_at_each({"xmake", "version"}, "a version",
                                      "dependency `{}` gives its version twice: in `xmake = \"{}\"` and in `version`",
                                      name, text);
            }
            spec->version = version;
        }
        dep.xmake = std::move(*spec);
        dep.system.package = name; // its imported target is `<name>::<name>`
        return finish(std::move(dep));
    }
    if (vcpkg != nullptr) {
        dep.kind = Dependency::Kind::Vcpkg;
        if (vcpkg->is_string() && !vcpkg->as_string().empty()) {
            dep.vcpkg.port = vcpkg->as_string();
        } else if (vcpkg->is_bool() && vcpkg->as_bool()) {
            dep.vcpkg.port = name;
        } else {
            return t.fail_at("vcpkg", "expected `true` or a port name",
                             "`{}.vcpkg` must be `true` or a vcpkg port name", t.context());
        }
        // vcpkg port names are lowercase letters, digits and `-`.
        if (!std::ranges::all_of(dep.vcpkg.port, [](char c) {
                return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-';
            })) {
            return t.fail_at("vcpkg", "not a port name",
                             "`{}.vcpkg`: `{}` is not a vcpkg port name (lowercase letters, digits and `-`)",
                             t.context(), dep.vcpkg.port);
        }
        dep.system.package = package.value_or(name);
        dep.system.version = version;
        dep.system.components = t.strings("components");
        return finish(std::move(dep));
    }
    dep.kind = Dependency::Kind::System;
    if (system->is_string()) {
        dep.system.package = system->as_string();
    } else if (system->is_bool() && system->as_bool()) {
        dep.system.package = package.value_or(name);
    } else {
        return t.fail_at("system", "expected `true` or a package name",
                         "`{}.system` must be `true` or a CMake package name", t.context());
    }
    dep.system.version = version;
    dep.system.components = t.strings("components");
    dep.system.pkg_config = pkg_config;
    return finish(std::move(dep));
}

/// The dependencies of the enclosing workspace, found when a `{ workspace = true }`
/// dependency first needs them. Null when the manifest is not in a workspace.
using WorkspaceLookup = std::function<Result<const WorkspaceSpec*>()>;

/// `name = { workspace = true, ... }`: the workspace's declaration, plus what a member
/// may add to it.
Result<Dependency> inherited_dependency(const std::string& name, const toml::Table& table, std::string_view section,
                                        const WorkspaceLookup& workspace) {
    const auto where = std::format("{}.{}", section, name);
    for (const auto& [key, added] : table) {
        if (key != "workspace" && key != "features" && key != "optional" && key != "default-features" &&
            key != "public") {
            return toml::fail_at(
                added, "can't be set here",
                "`{}` sets `workspace = true`, so its source comes from [workspace.dependencies]; only "
                "`features`, `optional`, `default-features` and `public` can be added here (found `{}`)",
                where, key);
        }
    }
    return TableView::validate(table, where,
                               {
                                   {"workspace", Kind::Bool},
                                   {"features", Kind::StringArray},
                                   {"optional", Kind::Bool},
                                   {"default-features", Kind::Bool},
                                   {"public", Kind::Bool},
                               })
        .and_then([&](const TableView& t) -> Result<Dependency> {
            if (!*t.boolean("workspace")) {
                return t.fail_at("workspace", "can only be `true`",
                                 "`{}.workspace` can only be `true`; to not use the workspace's declaration, give a "
                                 "source instead",
                                 where);
            }
            if (!workspace) {
                return t.fail_at("workspace", "not in a workspace",
                                 "`{}` sets `workspace = true`, but the package is not in a workspace", where);
            }
            return workspace().and_then([&](const WorkspaceSpec* spec) -> Result<Dependency> {
                const auto& deps = spec->dependencies;
                auto it = std::ranges::find(deps, name, &Dependency::name);
                if (it == deps.end()) {
                    return t.fail_at("workspace", "not in `[workspace.dependencies]`",
                                     "`{0}` sets `workspace = true`, but the workspace has no `{1}` in "
                                     "[workspace.dependencies]; add `{1} = \"<version>\"` there",
                                     where, name);
                }
                Dependency dep = *it;
                dep.inherited = true;
                for (const auto& f : t.strings("features")) {
                    if (!std::ranges::contains(dep.features, f)) {
                        dep.features.push_back(f);
                    }
                }
                dep.optional = t.boolean("optional").value_or(false);
                dep.default_features = t.boolean("default-features").value_or(dep.default_features);
                if (auto is_public = t.boolean("public")) {
                    dep.is_public = is_public;
                }
                return dep;
            });
        });
}

Result<Dependency> parse_dependency(const std::string& name, const toml::Value& value,
                                    const std::filesystem::path& root, std::string_view section,
                                    const WorkspaceLookup& workspace) {
    if (!is_valid_package_name(name)) {
        return toml::fail_at_key(value, "not a valid package name", "invalid dependency name `{}`: {}", name,
                                 package_name_rule(name));
    }
    if (value.is_string()) {
        return registry_dependency(name, value.as_string(), std::nullopt)
            .transform_error(toml::located(value, "not a version requirement"));
    }
    if (!value.is_table()) {
        return toml::fail_at(value, "expected a string or a table",
                             "dependency `{}` must be a version string or a table, found {}", name, value.type_name());
    }
    if (value.as_table().contains("workspace")) {
        return inherited_dependency(name, value.as_table(), section, workspace);
    }
    return TableView::validate(value.as_table(), std::format("{}.{}", section, name),
                               {
                                   {"git", Kind::String},
                                   {"tag", Kind::String},
                                   {"branch", Kind::String},
                                   {"rev", Kind::String},
                                   {"path", Kind::String},
                                   {"system", Kind::Any},
                                   {"vcpkg", Kind::Any},
                                   {"conan", Kind::Any},
                                   {"xmake", Kind::Any},
                                   {"remote", Kind::String},
                                   {"build-system", Kind::String},
                                   {"libs", Kind::StringArray},
                                   {"include-dirs", Kind::StringArray},
                                   {"package", Kind::String},
                                   {"version", Kind::String},
                                   {"registry", Kind::String},
                                   {"components", Kind::StringArray},
                                   {"pkg-config", Kind::String},
                                   {"targets", Kind::StringArray},
                                   {"options", Kind::StringArray},
                                   {"optional", Kind::Bool},
                                   {"features", Kind::StringArray},
                                   {"default-features", Kind::Bool},
                                   {"public", Kind::Bool},
                                   {"license", Kind::String},
                                   {"links", Kind::String},
                               })
        .and_then([&](const TableView& t) { return parse_dependency_table(name, t, root); });
}

Result<std::vector<Dependency>> parse_dependencies(const toml::Table* table, const std::filesystem::path& root,
                                                   std::string_view section, const WorkspaceLookup& workspace = {}) {
    std::vector<Dependency> deps;
    if (table == nullptr) {
        return deps;
    }
    for (const auto& [name, value] : *table) {
        auto dep = parse_dependency(name, value, root, section, workspace)
                       .transform_error(toml::located(value, "in this dependency"));
        if (!dep) {
            return forward_error(dep);
        }
        deps.push_back(std::move(*dep));
    }
    return deps;
}

/// `[target.<platform>.build]`: firmware settings, also of a virtual workspace.
Result<void> parse_target_builds(const TableView& top, Manifest& manifest) {
    const auto* targets = top.table("target");
    if (targets == nullptr) {
        return {};
    }
    for (const auto& [key, value] : *targets) {
        if (!value.is_table()) {
            return toml::fail_at(value, "expected a table", "`target.{}` must be a table", key);
        }
        if (auto checked = cfg::check_key(key); !checked) {
            return checked;
        }
        if (const auto* build = toml::find(value.as_table(), "build")) {
            const auto where = std::format("target.{}.build", toml::format_key(key));
            if (!build->is_table()) {
                return fail("`{}` must be a table", where);
            }
            auto parsed = TableView::validate(build->as_table(), where,
                                              {{"freestanding", Kind::Bool},
                                               {"linker-script", Kind::String},
                                               {"binary-formats", Kind::StringArray}})
                              .and_then([&](const TableView& t) -> Result<TargetBuildSpec> {
                                  TargetBuildSpec spec{.key = key,
                                                       .freestanding = t.boolean("freestanding"),
                                                       .linker_script = t.string("linker-script")};
                                  if (t.get("binary-formats") != nullptr) {
                                      spec.binary_formats = t.strings("binary-formats");
                                      for (const auto& f : *spec.binary_formats) {
                                          if (f != "elf" && f != "bin" && f != "hex") {
                                              return fail("`{}.binary-formats` has `{}`; the formats are \"elf\", "
                                                          "\"bin\" and \"hex\"",
                                                          where, f);
                                          }
                                      }
                                  }
                                  return spec;
                              });
            if (!parsed) {
                return forward_error(parsed);
            }
            manifest.target_builds.push_back(std::move(*parsed));
        }
    }
    return {};
}

/// `[target.<platform>.dependencies]` and `[target.<platform>.dev-dependencies]`
///: added to the package's lists with `platform` set, so the solver sees
/// them on every platform and cx.lock doesn't depend on the platform.
Result<void> parse_platform_dependencies(const TableView& top, Manifest& manifest, const WorkspaceLookup& workspace) {
    const auto* targets = top.table("target");
    if (targets == nullptr) {
        return {};
    }
    using Section = std::pair<std::string_view, std::vector<Dependency>*>;
    for (const auto& [key, value] : *targets) {
        if (!value.is_table()) {
            return toml::fail_at(value, "expected a table", "`target.{}` must be a table", key);
        }
        if (auto checked = cfg::check_key(key); !checked) {
            return checked;
        }
        for (const auto& [section, list] : std::array{Section{"dependencies", &manifest.dependencies},
                                                      Section{"dev-dependencies", &manifest.dev_dependencies}}) {
            const auto* table = toml::find(value.as_table(), section);
            if (table == nullptr) {
                continue;
            }
            const auto where = std::format("target.{}.{}", toml::format_key(key), section);
            if (!table->is_table()) {
                return fail("`{}` must be a table", where);
            }
            auto deps = parse_dependencies(&table->as_table(), manifest.root, where, workspace);
            if (!deps) {
                return forward_error(deps);
            }
            for (auto& dep : *deps) {
                const auto declared = [&](const std::vector<Dependency>& existing) {
                    return std::ranges::contains(existing, dep.name, &Dependency::name);
                };
                if (declared(manifest.dependencies) || declared(manifest.dev_dependencies)) {
                    return fail("`{}` is declared more than once (again in [{}]); declare each dependency in only one "
                                "section",
                                dep.name, where);
                }
                dep.platform = key;
                list->push_back(std::move(dep));
            }
        }
    }
    return {};
}

/// `authors = [{ name = "...", email = "..." }, "Name <email>"]`: tables as in uv, and
/// strings, the form older manifests use.
Result<std::vector<Author>> parse_authors(const toml::Value& value) {
    constexpr std::string_view kExample = "authors = [{ name = \"Ada Lovelace\", email = \"ada@example.com\" }]";
    if (!value.is_array()) {
        return fail("`package.authors` must be an array of authors, e.g. `{}`", kExample);
    }
    std::vector<Author> out;
    for (std::size_t i = 0; i < value.as_array().size(); ++i) {
        const auto& item = value.as_array()[i];
        const auto where = std::format("package.authors[{}]", i);
        Result<Author> author = item.is_string() ? parse_author(item.as_string())
                                : item.is_table()
                                    ? TableView::validate(item.as_table(), where,
                                                          {{"name", Kind::String}, {"email", Kind::String}})
                                          .transform([](const TableView& t) {
                                              return Author{.name = t.string("name"), .email = t.string("email")};
                                          })
                                    : Result<Author>{fail("must be a table or a string, found {}", item.type_name())};
        auto checked = std::move(author).and_then([](Author a) {
            return check_author(a).transform([&] { return std::move(a); });
        });
        if (!checked) {
            return fail("`{}`: {}; write it as `{}`", where, checked.error().message(), kExample);
        }
        out.push_back(std::move(*checked));
    }
    return out;
}

/// The fix for a `package.version` such as "1.2" or "v1.2.0".
std::optional<ErrorFix> complete_version(const TableView& package) {
    const auto* value = package.get("version");
    if (value == nullptr || value->span().length == 0) {
        return std::nullopt;
    }
    auto version = value->as_string();
    if (version.starts_with('v')) {
        version.erase(0, 1);
    }
    for (auto dots = std::ranges::count(version, '.'); dots < 2; ++dots) {
        version += ".0";
    }
    if (!Version::parse(version)) {
        return std::nullopt;
    }
    return ErrorFix{.message = "write all three numbers", .edits = {{value->span(), toml::quote(version)}}};
}

/** `package.interface-standard` and `package.c-standard`, once the package's language and standard are known. */
Result<void> parse_other_standards(const toml::Table& package, Manifest& manifest) {
    if (const auto* value = toml::find(package, "interface-standard")) {
        auto parsed = parse_standard(*value, manifest.language, "package.interface-standard");
        if (!parsed) {
            return forward_error(parsed);
        }
        if (standard_year(manifest.language, *parsed) > standard_year(manifest.language, manifest.standard)) {
            return toml::fail_at(*value, "newer than the package's standard",
                                 "`package.interface-standard = {}` is newer than `package.standard = {}`; the public "
                                 "headers can't need more than the package compiles with: raise `standard`, or lower "
                                 "`interface-standard`",
                                 *parsed, manifest.standard);
        }
        // Importers read the package's BMIs (and the standard library's) only with the standard they were built with.
        if (manifest.import_std && *parsed != manifest.standard) {
            return toml::fail_at(*value, "not the package's standard",
                                 "`package.interface-standard` can't differ from `package.standard` with `import-std = "
                                 "true`: what uses the library imports the same `std` module; remove it");
        }
        manifest.interface_standard = *parsed;
    }
    if (const auto* value = toml::find(package, "c-standard")) {
        if (manifest.language == Language::C) {
            return toml::fail_at_key(*value, "for C++ packages",
                                     "`package.c-standard` is the standard of a C++ package's C sources, and this "
                                     "package's language is C; use `standard`");
        }
        auto parsed = parse_standard(*value, Language::C, "package.c-standard");
        if (!parsed) {
            return forward_error(parsed);
        }
        manifest.c_standard = *parsed;
    }
    return {};
}

Result<void> parse_package(const toml::Table* table, Manifest& manifest) {
    if (table == nullptr) {
        return fail("missing [package] section; add `[package]` with a `name`");
    }
    // Quotes alone wouldn't make it a version.
    if (const auto it = table->find("version");
        it != table->end() && (it->second.is_integer() || it->second.is_float())) {
        const auto& version = it->second;
        return std::unexpected(with_fix(
            toml::surround(version, "\"", version.is_integer() ? ".0.0\"" : ".0\"", "write all three numbers"))(
            toml::fail_at(version, "expected a string",
                          "`package.version` must be a string, found {}; write three numbers in quotes, such as "
                          "\"1.2.0\"",
                          version.type_name())
                .error()));
    }
    return TableView::validate(
               *table, "package",
               {
                   {"name", Kind::String},         {"version", Kind::String},      {"description", Kind::String},
                   {"license", Kind::String},      {"usage", Kind::String},        {"authors", Kind::Any},
                   {"language", Kind::String},     {"standard", Kind::Any},        {"interface-standard", Kind::Any},
                   {"c-standard", Kind::Any},      {"default-run", Kind::String},  {"import-std", Kind::Bool},
                   {"freestanding", Kind::Bool},   {"publish", Kind::Bool},        {"cx-version", Kind::String},
                   {"include", Kind::StringArray}, {"exclude", Kind::StringArray}, {"metadata", Kind::Table},
                   {"build", Kind::String},
               })
        .and_then([&](const TableView& package) -> Result<void> {
            if (const auto* metadata = package.table("metadata")) {
                manifest.metadata = *metadata;
            }
            const auto name = package.string("name");
            if (!name) {
                return fail("missing `package.name`; add `name = \"<name>\"` to [package]");
            }
            if (!is_valid_package_name(*name)) {
                return package.fail_at("name", "not a valid package name", "invalid package name `{}`: {}", *name,
                                       package_name_rule(*name));
            }
            manifest.name = *name;
            manifest.version = package.string("version").value_or("0.1.0");
            if (auto parsed = Version::parse(manifest.version); !parsed) {
                return std::unexpected(with_fix(complete_version(package))(
                    package
                        .fail_at("version", "not a semantic version",
                                 "`package.version`: {}; write three numbers, such as \"1.2.0\"",
                                 parsed.error().message())
                        .error()));
            }
            manifest.description = package.string("description");
            manifest.license = package.string("license");
            if (const auto usage = package.string("usage")) {
                const auto file = std::filesystem::path{*usage}.lexically_normal();
                if (usage->empty() || file.has_root_path() || (!file.empty() && *file.begin() == "..")) {
                    return package.fail_at(
                        "usage", "not a file inside the package",
                        "`package.usage` must be a file inside the package, relative to cx.toml (e.g. "
                        "\"USAGE.md\"), not `{}`",
                        *usage);
                }
                manifest.usage = file.generic_string();
            }
            if (const auto build = package.string("build")) {
                if (*build != "cx" && *build != "cmake") {
                    return std::unexpected(package.one_of("build", {"cx", "cmake"})(
                        fail("`package.build` must be \"cx\" (the default: cx builds the package) or \"cmake\" "
                             "(its own CMakeLists.txt does, with cx providing the dependencies), not \"{}\"",
                             *build)
                            .error()));
                }
                manifest.cmake_build = *build == "cmake";
            }
            if (const auto cx_version = package.string("cx-version")) {
                auto parsed = parse_cx_version(*cx_version);
                if (!parsed) {
                    return package.fail_at("cx-version", "not a cx version", "`package.cx-version`: {}",
                                           parsed.error().message());
                }
                manifest.cx_version = std::move(*parsed);
            }
            if (const auto* authors = package.get("authors")) {
                auto parsed = parse_authors(*authors);
                if (!parsed) {
                    return forward_error(parsed);
                }
                manifest.authors = std::move(*parsed);
            }
            manifest.default_run = package.string("default-run");
            manifest.import_std = package.boolean("import-std").value_or(false);
            manifest.freestanding = package.boolean("freestanding").value_or(false);
            manifest.publish = package.boolean("publish").value_or(true);
            manifest.include = package.strings("include");
            manifest.exclude = package.strings("exclude");

            const auto language = package.string("language").value_or("c++");
            if (language == "c++" || language == "cpp" || language == "cxx") {
                manifest.language = Language::Cxx;
            } else if (language == "c") {
                manifest.language = Language::C;
            } else {
                return std::unexpected(package.one_of("language", {"c", "c++"})(
                    fail("unknown `package.language` \"{}\" (expected \"c\" or \"c++\"); leave it out for C++",
                         language)
                        .error()));
            }

            const auto* standard = package.get("standard");
            if (standard == nullptr) {
                manifest.standard = manifest.language == Language::Cxx ? 23 : 17;
                return {};
            }
            return parse_standard(*standard, manifest.language).transform([&](int s) { manifest.standard = s; });
        })
        .and_then([&] { return parse_other_standards(*table, manifest); });
}

/** `[build.cuda]` or `[build.hip]` (`lang` is "cuda" or "hip"). */
Result<std::optional<GpuSettings>> parse_gpu(const toml::Table* table, std::string_view lang) {
    if (table == nullptr) {
        return std::optional<GpuSettings>{};
    }
    const bool cuda = lang == "cuda";
    auto view = cuda ? TableView::validate(*table, "build.cuda",
                                           {{"architectures", Kind::StringArray},
                                            {"standard", Kind::Integer},
                                            {"required-features", Kind::StringArray},
                                            {"separable-compilation", Kind::Bool},
                                            {"compiler", Kind::String}})
                     : TableView::validate(*table, "build.hip",
                                           {{"architectures", Kind::StringArray},
                                            {"standard", Kind::Integer},
                                            {"required-features", Kind::StringArray}});
    return std::move(view).and_then([&](const TableView& t) -> Result<std::optional<GpuSettings>> {
        GpuSettings out;
        out.architectures = t.strings("architectures");
        for (const auto& arch : out.architectures) {
            // CUDA: 80, 90a, 86-real, 75-virtual, native, all, all-major; HIP: gfx90a, gfx1100, ...
            const bool keyword = arch == "native" || arch == "all" || arch == "all-major";
            const bool valid = cuda ? keyword || (!arch.empty() && std::isdigit(static_cast<unsigned char>(arch[0])))
                                    : arch.starts_with("gfx");
            const bool plain = std::ranges::all_of(
                arch, [](char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '-'; });
            if (!valid || !plain) {
                return fail("`build.{}.architectures` has `{}`; use {}", lang, arch,
                            cuda ? "compute capabilities such as \"80\" or \"90a\" (also \"86-real\"), or "
                                   "\"native\", \"all\" or \"all-major\""
                                 : "AMD GPU names such as \"gfx90a\" or \"gfx1100\"");
            }
        }
        if (cuda && std::ranges::contains(out.architectures, "native") && out.architectures.size() > 1) {
            return fail("`build.cuda.architectures`: \"native\" can't be combined with other architectures");
        }
        if (const auto standard = t.integer("standard")) {
            if (!std::ranges::contains(std::array{11, 14, 17, 20, 23, 26}, *standard)) {
                return fail("`build.{}.standard` is {}; use 11, 14, 17, 20, 23 or 26", lang, *standard);
            }
            out.standard = static_cast<int>(*standard);
        }
        // nvcc's settings: in [build.hip] they are unknown keys, which only warn.
        out.separable_compilation = cuda && t.boolean("separable-compilation").value_or(false);
        if (const auto compiler = cuda ? t.string("compiler") : std::nullopt) {
            if (*compiler != "nvcc" && *compiler != "clang") {
                return fail("`build.cuda.compiler` is `{}`; it must be \"nvcc\" or \"clang\"", *compiler);
            }
            out.compiler = *compiler;
        }
        out.required_features = t.strings("required-features");
        return std::optional{std::move(out)};
    });
}

/** `[build.sycl]`. */
Result<std::optional<SyclSettings>> parse_sycl(const toml::Table* table) {
    if (table == nullptr) {
        return std::optional<SyclSettings>{};
    }
    return TableView::validate(*table, "build.sycl",
                               {{"targets", Kind::StringArray}, {"required-features", Kind::StringArray}})
        .and_then([](const TableView& t) -> Result<std::optional<SyclSettings>> {
            SyclSettings out;
            out.targets = t.strings("targets");
            for (const auto& target : out.targets) {
                const bool plain = !target.empty() && std::ranges::all_of(target, [](char c) {
                    return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '-' || c == '_' || c == '.';
                });
                if (!plain) {
                    return t.fail_at_item("targets", target, "not a target name",
                                          "`build.sycl.targets` has `{}`; use the compiler's target names, such as "
                                          "\"spir64\", \"spir64_x86_64\" or \"nvptx64-nvidia-cuda\"",
                                          target);
                }
            }
            out.required_features = t.strings("required-features");
            return std::optional{std::move(out)};
        });
}

Result<void> parse_build(const toml::Table* table, BuildSettings& build) {
    if (table == nullptr) {
        return {};
    }
    return TableView::validate(*table, "build",
                               {
                                   {"defines", Kind::StringArray},
                                   {"flags", Kind::StringArray},
                                   {"c-flags", Kind::StringArray},
                                   {"cxx-flags", Kind::StringArray},
                                   {"link-flags", Kind::StringArray},
                                   {"link-libraries", Kind::StringArray},
                                   {"include-dirs", Kind::StringArray},
                                   {"warnings", Kind::Bool},
                                   {"precompiled-headers", Kind::StringArray},
                                   {"unity", Kind::Bool},
                                   {"backend", Kind::String},
                                   {"module-scan", Kind::String},
                                   {"cuda", Kind::Table},
                                   {"hip", Kind::Table},
                                   {"sycl", Kind::Table},
                               })
        .and_then([&](const TableView& b) -> Result<TableView> {
            if (const auto backend = b.string("backend")) {
                if (*backend != "cmake" && *backend != "ninja" && *backend != "auto") {
                    return std::unexpected(b.one_of("backend", {"cmake", "ninja", "auto"})(
                        fail("`build.backend` is `{}`; it must be \"cmake\", \"ninja\" or \"auto\"", *backend)
                            .error()));
                }
                build.backend = *backend;
            }
            if (const auto scan = b.string("module-scan")) {
                if (*scan != "text" && *scan != "p1689") {
                    return std::unexpected(b.one_of("module-scan", {"text", "p1689"})(
                        fail("`build.module-scan` is `{}`; it must be \"text\" or \"p1689\"", *scan).error()));
                }
                build.module_scan = *scan;
            }
            auto cuda = parse_gpu(b.table("cuda"), "cuda");
            if (!cuda) {
                return forward_error(cuda);
            }
            auto hip = parse_gpu(b.table("hip"), "hip");
            if (!hip) {
                return forward_error(hip);
            }
            auto sycl = parse_sycl(b.table("sycl"));
            if (!sycl) {
                return forward_error(sycl);
            }
            build.cuda = std::move(*cuda);
            build.hip = std::move(*hip);
            build.sycl = std::move(*sycl);
            return b;
        })
        .transform([&](const TableView& b) {
            build.precompiled_headers = b.strings("precompiled-headers");
            build.unity = b.boolean("unity").value_or(false);
            build.defines = b.strings("defines");
            build.flags = b.strings("flags");
            build.c_flags = b.strings("c-flags");
            build.cxx_flags = b.strings("cxx-flags");
            build.link_flags = b.strings("link-flags");
            build.link_libraries = b.strings("link-libraries");
            build.include_dirs = b.strings("include-dirs");
            build.warnings = b.boolean("warnings").value_or(true);
        });
}

Result<std::string> parse_opt_level(const toml::Value& value, std::string_view where) {
    if (value.is_integer() && value.as_integer() >= 0 && value.as_integer() <= 3) {
        return std::to_string(value.as_integer());
    }
    if (value.is_string()) {
        const auto& text = value.as_string();
        if (text == "0" || text == "1" || text == "2" || text == "3" || text == "s" || text == "z") {
            return text;
        }
    }
    return toml::fail_at(value, "not an optimization level", "`{}.opt-level` must be 0, 1, 2, 3, \"s\" or \"z\"",
                         where);
}

Result<void> check_sanitizers(const std::vector<std::string>& sanitizers, std::string_view where) {
    for (const auto& s : sanitizers) {
        if (!is_known_sanitizer(s)) {
            return fail("unknown sanitizer `{}` in `{}.sanitizers` (expected address, undefined, thread, memory or "
                        "leak)",
                        s, where);
        }
    }
    // The compilers refuse these combinations; say so before CMake does.
    const auto has = [&](std::string_view s) { return std::ranges::contains(sanitizers, s); };
    for (const auto& [a, b] : {std::pair{"address", "thread"}, {"address", "memory"}, {"thread", "memory"}}) {
        if (has(a) && has(b)) {
            return fail("`{}.sanitizers`: `{}` and `{}` cannot be used together", where, a, b);
        }
    }
    return {};
}

Result<void> parse_profiles(const toml::Table* table, Manifest& manifest) {
    if (table == nullptr) {
        return {};
    }
    for (const auto& [name, value] : *table) {
        const auto where = std::format("profile.{}", name);
        if (!is_valid_profile_name(name)) {
            return toml::fail_at_key(
                value, "not a valid profile name",
                "invalid profile name `{}`: use letters, digits, `-` and `_`, starting with a letter "
                "(`cx` and `package` are reserved)",
                name);
        }
        if (!value.is_table()) {
            return toml::fail_at(value, "expected a table", "`{}` must be a table", where);
        }
        auto view = TableView::validate(value.as_table(), where,
                                        {
                                            {"inherits", Kind::String},
                                            {"opt-level", Kind::Any},
                                            {"debug", Kind::Bool},
                                            {"lto", Kind::Bool},
                                            {"sanitizers", Kind::StringArray},
                                            {"unity", Kind::Bool},
                                            {"unity-batch-size", Kind::Integer},
                                            {"reproducible", Kind::Bool},
                                            {"standard", Kind::Any},
                                            {"defines", Kind::StringArray},
                                            {"flags", Kind::StringArray},
                                            {"c-flags", Kind::StringArray},
                                            {"cxx-flags", Kind::StringArray},
                                            {"link-flags", Kind::StringArray},
                                        });
        if (!view) {
            return forward_error(view);
        }
        ProfileSpec spec;
        spec.inherits = view->string("inherits");
        if ((name == "debug" || name == "release") && spec.inherits) { // coverage and fuzz may build on another
            return view->fail_at("inherits", "remove this",
                                 "the built-in profile `{}` cannot inherit from another profile; remove `{}.inherits`",
                                 name, where);
        }
        if (const auto* level = view->get("opt-level")) {
            auto parsed = parse_opt_level(*level, where);
            if (!parsed) {
                return forward_error(parsed);
            }
            spec.opt_level = std::move(*parsed);
        }
        spec.debug = view->boolean("debug");
        spec.lto = view->boolean("lto");
        spec.unity = view->boolean("unity");
        spec.reproducible = view->boolean("reproducible");
        if (const auto* standard = view->get("standard")) {
            // A virtual workspace's members may use either language; each member checks it again.
            auto parsed = manifest.is_virtual ? parse_standard(*standard, Language::Cxx).or_else([&](const Error&) {
                return parse_standard(*standard, Language::C);
            })
                                              : parse_standard(*standard, manifest.language);
            if (!parsed) {
                auto described = parsed.transform_error(context(std::format("in `{}.standard`", where)));
                return forward_error(described);
            }
            spec.standard = *parsed;
        }
        if (const auto batch = view->integer("unity-batch-size")) {
            if (*batch < 1 || *batch > 1000) {
                return view->fail_at("unity-batch-size", "not between 1 and 1000",
                                     "`{}.unity-batch-size` must be between 1 and 1000, not {}", where, *batch);
            }
            spec.unity_batch_size = static_cast<int>(*batch);
        }
        if (view->get("sanitizers") != nullptr) {
            spec.sanitizers = view->strings("sanitizers");
            if (auto checked = check_sanitizers(*spec.sanitizers, where)
                                   .transform_error(view->located("sanitizers", "not a valid set of sanitizers"));
                !checked) {
                return checked;
            }
        }
        spec.defines = view->strings("defines");
        spec.flags = view->strings("flags");
        spec.c_flags = view->strings("c-flags");
        spec.cxx_flags = view->strings("cxx-flags");
        spec.link_flags = view->strings("link-flags");
        manifest.profiles.emplace(name, std::move(spec));
    }
    // Missing parents and inheritance cycles are errors in the manifest itself, and so is a
    // standard below the package's own.
    for (const auto& [name, _] : manifest.profiles) {
        const auto* declared = toml::find(*table, name);
        const auto in_profile = toml::located(declared != nullptr ? *declared : toml::Value{}, "in this profile");
        auto resolved = resolve_profile(manifest, name).transform_error(in_profile);
        if (!resolved) {
            return forward_error(resolved);
        }
        if (!manifest.is_virtual) {
            if (auto checked = check_profile_standard(manifest, *resolved).transform_error(in_profile); !checked) {
                return checked;
            }
        }
    }
    return {};
}

Result<void> parse_resolver(const toml::Table* table, Manifest& manifest) {
    if (table == nullptr) {
        return {};
    }
    const auto policy = [](const TableView& r, std::string_view key) -> Result<ResolverSpec::Policy> {
        const auto mode = r.string(key).value_or("fallback");
        if (mode == "fallback") {
            return ResolverSpec::Policy::Fallback;
        }
        if (mode == "deny") {
            return ResolverSpec::Policy::Deny;
        }
        if (mode == "allow") {
            return ResolverSpec::Policy::Allow;
        }
        return std::unexpected(
            r.one_of(key, {"fallback", "deny", "allow"})(fail("unknown `resolver.{}` \"{}\" (expected \"fallback\", "
                                                              "\"deny\" or \"allow\"); leave it out for \"fallback\"",
                                                              key, mode)
                                                             .error()));
    };
    // `name = "<requirement>"` tables.
    const auto requirements = [](const toml::Table* list,
                                 std::string_view key) -> Result<std::map<std::string, ResolverRequirement>> {
        std::map<std::string, ResolverRequirement> out;
        if (list == nullptr) {
            return out;
        }
        for (const auto& [name, value] : *list) {
            if (!is_valid_package_name(name)) {
                return toml::fail_at_key(value, "not a valid package name",
                                         "`resolver.{}`: `{}` is not a package name; use letters, digits, `-` and `_`, "
                                         "starting with a letter",
                                         key, name);
            }
            if (!value.is_string()) {
                return toml::fail_at(value, "expected a string",
                                     "`resolver.{}.{}` must be a version requirement such as \">=1.3.1\"", key, name);
            }
            auto versions = VersionSet::parse_requirement(value.as_string());
            if (!versions) {
                return toml::fail_at(value, "not a version requirement",
                                     "`resolver.{}.{}`: {}; write a range such as \">=1.3.1\" or \"^2\"", key, name,
                                     versions.error().message());
            }
            out.emplace(name, ResolverRequirement{.requirement = value.as_string(), .versions = std::move(*versions)});
        }
        return out;
    };
    return TableView::validate(*table, "resolver",
                               {{"incompatible-standards", Kind::String},
                                {"incompatible-cx-versions", Kind::String},
                                {"max-standard", Kind::Any},
                                {"constraints", Kind::Table},
                                {"overrides", Kind::Table},
                                {"exclude-newer", Kind::String},
                                {"cooldown", Kind::String}})
        .and_then([&](const TableView& r) -> Result<void> {
            auto constraints = requirements(r.table("constraints"), "constraints");
            if (!constraints) {
                return forward_error(constraints);
            }
            manifest.resolver.constraints = std::move(*constraints);
            auto overrides = requirements(r.table("overrides"), "overrides");
            if (!overrides) {
                return forward_error(overrides);
            }
            manifest.resolver.overrides = std::move(*overrides);
            auto standards = policy(r, "incompatible-standards");
            if (!standards) {
                return forward_error(standards);
            }
            manifest.resolver.incompatible_standards = *standards;
            auto cx_versions = policy(r, "incompatible-cx-versions");
            if (!cx_versions) {
                return forward_error(cx_versions);
            }
            manifest.resolver.incompatible_cx_versions = *cx_versions;
            if (const auto newer = r.string("exclude-newer")) {
                auto seconds = time::parse_rfc3339(*newer);
                if (!seconds) {
                    return r.fail_at("exclude-newer", "not a valid time", "`resolver.exclude-newer`: {}",
                                     seconds.error().message());
                }
                manifest.resolver.exclude_newer = ResolverTime{.seconds = *seconds, .text = *newer};
            }
            if (const auto cooldown = r.string("cooldown")) {
                auto seconds = time::parse_duration(*cooldown);
                if (!seconds) {
                    return r.fail_at("cooldown", "not a valid duration", "`resolver.cooldown`: {}",
                                     seconds.error().message());
                }
                manifest.resolver.cooldown = ResolverTime{.seconds = *seconds, .text = *cooldown};
            }
            if (const auto* max = r.get("max-standard")) {
                auto parsed = parse_standard(*max, manifest.language);
                if (!parsed) {
                    return r.fail_at("max-standard", "not a valid standard", "`resolver.max-standard`: {}",
                                     parsed.error().message());
                }
                manifest.resolver.max_standard = *parsed;
            }
            return {};
        });
}

Result<void> parse_test(const toml::Table* table, Manifest& manifest) {
    if (table == nullptr) {
        return {};
    }
    return TableView::validate(*table, "test",
                               {{"timeout", Kind::Integer}, {"framework", Kind::String}, {"programs", Kind::Table}})
        .and_then([&](const TableView& t) -> Result<void> {
            if (const auto framework = t.string("framework")) {
                if (manifest.is_virtual) {
                    return t.fail_at("framework", "a virtual workspace has no tests",
                                     "`test.framework` applies to a package's own tests, and a virtual workspace has "
                                     "none; set it in each member's cx.toml");
                }
                if (auto checked =
                        check_test_framework(*framework, "test.framework")
                            .transform_error(t.one_of("framework", {"gtest", "catch2", "doctest", "cx", "none"}));
                    !checked) {
                    return forward_error(checked);
                }
                manifest.test.framework = *framework;
            }
            // `[test.programs.<name>]`: one test program's own framework (`[[test]]` would clash with `[test]`).
            if (const auto* programs = t.table("programs")) {
                if (manifest.is_virtual) {
                    return fail("`[test.programs]` applies to a package's own tests, and a virtual workspace has "
                                "none; set it in the member's cx.toml");
                }
                for (const auto& [name, value] : *programs) {
                    if (!value.is_table()) {
                        return toml::fail_at(value, "expected a table",
                                             "`test.programs.{0}` must be a table: write `[test.programs.{0}]` with "
                                             "`framework = \"...\"`",
                                             name);
                    }
                    auto program =
                        TableView::validate(value.as_table(), "test.programs." + name, {{"framework", Kind::String}});
                    if (!program) {
                        return forward_error(program);
                    }
                    const auto framework = program->string("framework");
                    if (!framework) {
                        return toml::fail_at(value, "needs a `framework`", "`[test.programs.{}]` needs a `framework`",
                                             name);
                    }
                    if (auto checked = check_test_framework(*framework, "test.programs." + name + ".framework")
                                           .transform_error(program->one_of(
                                               "framework", {"gtest", "catch2", "doctest", "cx", "none"}));
                        !checked) {
                        return forward_error(checked);
                    }
                    manifest.tests.push_back(
                        {.name = name, .path = std::nullopt, .required_features = {}, .harness = *framework});
                }
            }
            if (const auto timeout = t.integer("timeout")) {
                if (*timeout <= 0) {
                    return t.fail_at("timeout", "not a positive number",
                                     "`test.timeout` must be a positive number of seconds, not {}; leave it out for no "
                                     "limit",
                                     *timeout);
                }
                manifest.test.timeout = *timeout;
            }
            return {};
        });
}

/// `[policy]`, with its `[[policy.exception]]` array.
Result<void> parse_dist(const toml::Table* table, Manifest& manifest) {
    if (table == nullptr) {
        return {};
    }
    return TableView::validate(*table, "dist",
                               {{"targets", Kind::StringArray},
                                {"include", Kind::StringArray},
                                {"installers", Kind::StringArray},
                                {"sbom", Kind::Bool},
                                {"profile", Kind::String},
                                {"url", Kind::String},
                                {"manifest", Kind::String},
                                {"strip", Kind::Bool}})
        .and_then([&](const TableView& d) -> Result<void> {
            DistSpec dist{.targets = d.strings("targets"),
                          .include = d.strings("include"),
                          .installers = d.strings("installers"),
                          .sbom = d.boolean("sbom").value_or(false),
                          .profile = d.string("profile"),
                          .url = d.string("url"),
                          .manifest = d.string("manifest"),
                          .strip = d.boolean("strip").value_or(false)};
            if (dist.manifest &&
                (!dist.manifest->ends_with(".toml") || dist.manifest->find_first_of("/\\") != std::string::npos ||
                 dist.manifest->starts_with('.'))) {
                return d.fail_at(
                    "manifest", "not a `.toml` file name",
                    "`dist.manifest` must be a file name ending in `.toml`, such as \"release.toml\", not `{}`",
                    *dist.manifest);
            }
            for (const auto& installer : dist.installers) {
                if (installer != "shell" && installer != "powershell") {
                    return d.fail_at_item("installers", installer, "unknown installer",
                                          "`dist.installers`: unknown installer `{}`; use \"shell\" (install.sh) or "
                                          "\"powershell\" (install.ps1)",
                                          installer);
                }
            }
            if (!dist.installers.empty() && !dist.url) {
                return d.fail_at("installers", "needs `dist.url`",
                                 "`dist.installers` needs `dist.url`, where the release files are served, e.g. `url = "
                                 "\"https://github.com/<owner>/<repo>/releases\"`");
            }
            if (dist.url && !dist.url->starts_with("https://") && !dist.url->starts_with("http://") &&
                !dist.url->starts_with("file://")) {
                return d.fail_at("url", "not a supported URL",
                                 "`dist.url` must be an https://, http:// or file:// URL, not `{}`", *dist.url);
            }
            for (const auto& target : dist.targets) {
                if (target.empty() || target.find_first_of(" /\\") != std::string::npos) {
                    return d.fail_at_item("targets", target, "not a target triple",
                                          "`dist.targets`: `{}` is not a target triple", target);
                }
            }
            manifest.dist = std::move(dist);
            return {};
        });
}

Result<void> parse_policy(const toml::Table* table, Manifest& manifest) {
    if (table == nullptr) {
        return {};
    }
    return TableView::validate(*table, "policy",
                               {{"licenses", Kind::StringArray},
                                {"unlicensed", Kind::String},
                                {"sources", Kind::StringArray},
                                {"deny", Kind::StringArray},
                                {"dev", Kind::Bool},
                                {"exception", Kind::Any}})
        .and_then([&](const TableView& p) -> Result<void> {
            PolicySpec policy;
            if (p.get("licenses") != nullptr) {
                policy.licenses = p.strings("licenses");
                for (const auto& license : *policy.licenses) {
                    auto parsed = spdx::parse(license);
                    if (!parsed) {
                        return p.fail_at_item("licenses", license, "not an SPDX license", "`policy.licenses`: {}",
                                              parsed.error().message());
                    }
                    if ((*parsed)->kind != spdx::Expression::Kind::License) {
                        return p.fail_at_item(
                            "licenses", license, "more than one license",
                            "`policy.licenses`: `{}` is an expression; list each allowed license on its own", license);
                    }
                }
            }
            const auto unlicensed = p.string("unlicensed").value_or("warn");
            if (unlicensed == "deny") {
                policy.unlicensed = PolicySpec::Unlicensed::Deny;
            } else if (unlicensed == "warn") {
                policy.unlicensed = PolicySpec::Unlicensed::Warn;
            } else if (unlicensed == "allow") {
                policy.unlicensed = PolicySpec::Unlicensed::Allow;
            } else {
                return std::unexpected(p.one_of("unlicensed", {"deny", "warn", "allow"})(
                    fail("unknown `policy.unlicensed` \"{}\" (expected \"deny\", \"warn\" or \"allow\")", unlicensed)
                        .error()));
            }
            if (p.get("sources") != nullptr) {
                policy.sources = p.strings("sources");
            }
            policy.deny = p.strings("deny");
            for (const auto& entry : policy.deny) {
                const auto at = entry.find('@');
                const auto name = entry.substr(0, at);
                if (!is_valid_package_name(name)) {
                    return p.fail_at_item(
                        "deny", entry, "not a package name",
                        "`policy.deny`: `{}` is not a package name (write `name` or `name@<requirement>`)", entry);
                }
                if (at != std::string::npos) {
                    if (auto req = VersionSet::parse_requirement(entry.substr(at + 1)); !req) {
                        return p.fail_at_item("deny", entry, "not a version requirement", "`policy.deny`: `{}`: {}",
                                              entry, req.error().message());
                    }
                }
            }
            policy.dev = p.boolean("dev").value_or(true);
            if (const auto* exceptions = p.get("exception")) {
                if (!exceptions->is_array()) {
                    return std::unexpected(with_fix(toml::double_brackets(*p.get("exception")))(
                        p.fail_at("exception", "expected an array of tables",
                                  "`policy.exception` must be an array of tables; write `[[policy.exception]]`")
                            .error()));
                }
                std::size_t i = 0;
                for (const auto& item : exceptions->as_array()) {
                    const auto where = std::format("policy.exception[{}]", i++);
                    if (!item.is_table()) {
                        return toml::fail_at(item, "expected a table",
                                             "`{}` must be a table: write `[[policy.exception]]`", where);
                    }
                    auto e = TableView::validate(item.as_table(), where,
                                                 {{"package", Kind::String},
                                                  {"license", Kind::String},
                                                  {"source", Kind::String},
                                                  {"reason", Kind::String}});
                    if (!e) {
                        return forward_error(e);
                    }
                    PolicyException exception{.package = e->string("package").value_or(""),
                                              .license = e->string("license"),
                                              .source = e->string("source"),
                                              .reason = e->string("reason").value_or("")};
                    if (exception.package.empty() || exception.reason.empty()) {
                        return toml::fail_at(item, "needs `package` and `reason`",
                                             "`{}` needs `package` and `reason` (why the exception is fine)", where);
                    }
                    if (exception.license) {
                        if (auto parsed = spdx::parse(*exception.license); !parsed) {
                            return e->fail_at("license", "not an SPDX license", "`{}.license`: {}", where,
                                              parsed.error().message());
                        }
                    }
                    policy.exceptions.push_back(std::move(exception));
                }
            }
            manifest.policy = std::move(policy);
            return {};
        });
}

Result<void> parse_lib(const toml::Table* table, Manifest& manifest) {
    if (table == nullptr) {
        return {};
    }
    return TableView::validate(*table, "lib",
                               {{"kind", Kind::String}, {"links", Kind::String}, {"modules", Kind::Table}})
        .and_then([&](const TableView& lib) -> Result<void> {
            manifest.links = lib.string("links");
            if (manifest.links && !links::is_valid_name(*manifest.links)) {
                return lib.fail_at("links", "not a library name",
                                   "`lib.links` must name a native library, e.g. \"z\" for zlib (letters, digits, `.`, "
                                   "`_`, `+` and `-`)");
            }
            if (const auto* modules = lib.get("modules")) {
                auto view = TableView::validate(modules->as_table(), "lib.modules",
                                                {{"files", Kind::StringArray}, {"required-features", Kind::StringArray}});
                if (!view) {
                    return forward_error(view);
                }
                ModuleUnitsSpec spec{.files = view->strings("files"),
                                     .required_features = view->strings("required-features")};
                if (spec.files.empty()) {
                    return lib.fail_at(
                        "modules", "needs `files`",
                        "`lib.modules` needs `files`, the module units to build, such as "
                        "`modules = {{ files = [\"modules/*.cppm\"], required-features = [\"module\"] }}`");
                }
                for (const auto& file : spec.files) {
                    const std::filesystem::path p{file};
                    if (p.is_absolute() || std::ranges::contains(p, std::filesystem::path{".."})) {
                        return view->fail_at_item(
                            "files", file, "not a path inside the package",
                            "`lib.modules` files `{}` must be a path inside the package, relative to its "
                            "cx.toml",
                            file);
                    }
                    if (*p.begin() == "src") {
                        return view->fail_at_item(
                            "files", file, "always part of the library",
                            "`lib.modules` files `{}` is in `src/`, whose module units are always part of "
                            "the library; move the optional ones out of `src/` (e.g. to `modules/`)",
                            file);
                    }
                }
                manifest.lib_modules = std::move(spec);
            }
            const auto kind = lib.string("kind").value_or("static");
            if (kind == "static") {
                manifest.library_kind = LibraryKind::Static;
            } else if (kind == "shared") {
                manifest.library_kind = LibraryKind::Shared;
            } else if (kind == "both") {
                manifest.library_kind = LibraryKind::Both;
            } else {
                return std::unexpected(lib.one_of("kind", {"static", "shared", "both"})(
                    fail("unknown `lib.kind` \"{}\" (expected \"static\", \"shared\" or \"both\"); leave it out for a "
                         "static library",
                         kind)
                        .error()));
            }
            return {};
        });
}

/// `[[bench]] harness`; the same values as `bench::parse_harness`.
Result<void> check_bench_harness(std::string_view harness) {
    for (std::string_view known : {"google-benchmark", "nanobench", "catch2", "none"}) {
        if (harness == known) {
            return {};
        }
    }
    return fail("unknown `harness = \"{}\"` in `[[bench]]` (expected \"google-benchmark\", \"nanobench\", "
                "\"catch2\" or \"none\")",
                harness);
}

/// `[[bin]]`, `[[example]]`, `[[bench]]` or `[[fuzz]]`.
Result<std::vector<TargetSpec>> parse_targets(const toml::Value* value, std::string_view section) {
    std::vector<TargetSpec> out;
    if (value == nullptr) {
        return out;
    }
    if (!value->is_array()) {
        return std::unexpected(with_fix(toml::double_brackets(*value))(
            toml::fail_at(*value, "expected an array of tables", "`{0}` must be an array of tables; write `[[{0}]]`",
                          section)
                .error()));
    }
    for (const auto& item : value->as_array()) {
        if (!item.is_table()) {
            return std::unexpected(with_fix(toml::double_brackets(*value))(
                toml::fail_at(*value, "expected an array of tables",
                              "`{0}` must be an array of tables; write `[[{0}]]`", section)
                    .error()));
        }
        auto view = TableView::validate(item.as_table(), std::string{section},
                                        {
                                            {"name", Kind::String},
                                            {"path", Kind::String},
                                            {"required-features", Kind::StringArray},
                                            {"harness", Kind::String},
                                        });
        if (!view) {
            return forward_error(view);
        }
        const auto harness = view->string("harness");
        if (harness) {
            if (section != "bench") {
                return view->fail_at("harness", "only for `[[bench]]`",
                                     "`harness` is only for `[[bench]]`, not `[[{}]]`", section);
            }
            if (auto checked = check_bench_harness(*harness).transform_error(
                    view->one_of("harness", {"google-benchmark", "nanobench", "catch2", "none"}));
                !checked) {
                return forward_error(checked);
            }
        }
        const auto name = view->string("name");
        if (!name) {
            return toml::fail_at(item, "needs a `name`", "every `[[{}]]` needs a `name`; add `name = \"<name>\"`",
                                 section);
        }
        if (!is_valid_name(*name)) {
            return view->fail_at("name", "not a valid name",
                                 "invalid {} name `{}`: use letters, digits, `-` and `_`, starting with a letter",
                                 section, *name);
        }
        if (std::ranges::contains(out, *name, &TargetSpec::name)) {
            return view->fail_at("name", "this name is already used",
                                 "`[[{}]]` `{}` is defined more than once; rename or remove one of them", section,
                                 *name);
        }
        out.push_back({
            .name = *name,
            .path = view->string("path"),
            .required_features = view->strings("required-features"),
            .harness = harness,
        });
    }
    return out;
}

Result<void> check_required_features(const Manifest& manifest) {
    std::vector<std::pair<std::string_view, std::vector<std::string>>> gpu_features;
    for (const auto& [gpu, lang] : {std::pair{&manifest.build.cuda, "cuda"}, std::pair{&manifest.build.hip, "hip"}}) {
        if (*gpu) {
            gpu_features.emplace_back(lang, (*gpu)->required_features);
        }
    }
    if (manifest.build.sycl) {
        gpu_features.emplace_back("sycl", manifest.build.sycl->required_features);
    }
    for (const auto& [lang, required] : gpu_features) {
        for (const auto& feature : required) {
            const bool optional_dep = std::ranges::any_of(
                manifest.dependencies, [&](const Dependency& d) { return d.optional && d.name == feature; });
            if (!manifest.features.contains(feature) && !optional_dep) {
                return fail("`build.{}.required-features` names the feature `{}`, which is not defined in "
                            "[features]; add `{} = []` to [features]",
                            lang, feature, feature);
            }
        }
    }
    if (manifest.lib_modules) {
        for (const auto& feature : manifest.lib_modules->required_features) {
            const bool optional_dep = std::ranges::any_of(
                manifest.dependencies, [&](const Dependency& d) { return d.optional && d.name == feature; });
            if (!manifest.features.contains(feature) && !optional_dep) {
                return fail("`lib.modules.required-features` names the feature `{}`, which is not defined in "
                            "[features]; add `{} = []` to [features]",
                            feature, feature);
            }
        }
    }
    for (const auto* list : {&manifest.bins, &manifest.examples, &manifest.benches, &manifest.fuzz_targets}) {
        for (const auto& target : *list) {
            for (const auto& feature : target.required_features) {
                const bool optional_dep = std::ranges::any_of(manifest.dependencies, [&](const Dependency& d) {
                    return d.optional && d.name == feature;
                });
                if (!manifest.features.contains(feature) && !optional_dep) {
                    return fail("target `{}` requires the feature `{}`, which is not defined in [features]",
                                target.name, feature);
                }
            }
        }
    }
    return {};
}

Result<void> parse_features(const toml::Table* table, Manifest& manifest) {
    const auto find_dep = [&](std::string_view name) -> const Dependency* {
        auto it = std::ranges::find(manifest.dependencies, name, &Dependency::name);
        return it == manifest.dependencies.end() ? nullptr : &*it;
    };
    for (const auto& dep : manifest.dev_dependencies) {
        if (dep.optional) {
            return fail("dev-dependency `{}` cannot be optional", dep.name);
        }
    }
    for (const auto& dep : manifest.dependencies) {
        if (!dep.features.empty() && dep.kind == Dependency::Kind::System) {
            return fail("dependency `{}` is a system package and has no features", dep.name);
        }
        if (!dep.features.empty() && (dep.kind == Dependency::Kind::Conan || dep.kind == Dependency::Kind::Xmake)) {
            return fail("dependency `{}` is a{} package, which has options instead of features; pass them with "
                        "`options = [\"KEY=VALUE\"]`",
                        dep.name, dep.kind == Dependency::Kind::Conan ? " Conan" : "n xmake");
        }
        if (!dep.features.empty() && dep.kind != Dependency::Kind::Vcpkg && dep.build_system != BuildSystem::Auto &&
            dep.build_system != BuildSystem::CMake) {
            return fail("dependency `{}` is built with {} and has no features; pass options with `options`", dep.name,
                        to_string(dep.build_system));
        }
    }
    if (table == nullptr) {
        return {};
    }
    for (const auto& [feature, value] : *table) {
        if (!is_valid_feature_name(feature)) {
            return toml::fail_at_key(value, "not a valid feature name", "invalid feature name `{}`", feature);
        }
        if (const auto* dep = find_dep(feature); dep != nullptr && dep->optional) {
            return toml::fail_at_key(
                value, "already an optional dependency",
                "feature `{0}` has the same name as the optional dependency `{0}`; optional dependencies "
                "are already features",
                feature);
        }
        if (!value.is_array()) {
            return toml::fail_at(value, "expected an array of strings", "`features.{}` must be an array of strings",
                                 feature);
        }
        std::vector<std::string> items;
        for (const auto& item : value.as_array()) {
            if (!item.is_string()) {
                return toml::fail_at(value, "expected an array of strings", "`features.{}` must be an array of strings",
                                     feature);
            }
            const auto& text = item.as_string();
            if (text.starts_with("dep:")) {
                const auto* dep = find_dep(std::string_view{text}.substr(4));
                if (dep == nullptr || !dep->optional) {
                    return toml::fail_at(item, "not an optional dependency",
                                         "feature `{}` enables `{}`, but `{}` is not an optional dependency", feature,
                                         text, text.substr(4));
                }
            } else if (const auto split = split_package_item(text); split) {
                // "dep/feature", "dep?/feature" (only if dep is enabled anyway) or "dep/KEY=VALUE".
                const auto what = split->second;
                const auto dep_name =
                    split->first.substr(0, split->first.size() - (split->first.ends_with('?') ? 1 : 0));
                const auto* dep = find_dep(dep_name);
                // Conan and xmake packages take options (`dep/KEY=VALUE`), never features.
                const bool takes_options = dep != nullptr && (dep->kind == Dependency::Kind::Conan ||
                                                              dep->kind == Dependency::Kind::Xmake);
                if (takes_options && what.find('=') == std::string_view::npos) {
                    return toml::fail_at(
                        item, "has options, not features",
                        "feature `{}` enables `{}`, but `{}` has options, not features; write `{}/KEY=VALUE`", feature,
                        text, dep_name, dep_name);
                }
                if (dep == nullptr && find_dep(text) != nullptr && find_dep(text)->optional) {
                    // `scope/name` alone reads as the feature `name` of a dependency `scope`.
                    return toml::fail_at(
                        item, "ambiguous",
                        "feature `{0}` enables `{1}`, which reads as the feature `{2}` of `{3}`; write "
                        "`dep:{1}` for the optional dependency `{1}`",
                        feature, text, what, dep_name);
                }
                if (dep == nullptr || (dep->is_external() && !takes_options)) {
                    return toml::fail_at(
                        item, "not a dependency with features",
                        "feature `{}` enables `{}`, but `{}` is not a dependency with features{}", feature, text,
                        dep_name,
                        dep != nullptr && dep->kind == Dependency::Kind::Vcpkg
                            ? "; list the vcpkg port's features in its declaration (`features = [...]`)"
                            : "");
                }
                if (const auto eq = what.find('='); eq != std::string_view::npos) {
                    const auto key = what.substr(0, eq);
                    const bool valid_key = !key.empty() && std::ranges::all_of(key, [](char c) {
                        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                               c == '_' || c == '-' || c == '.';
                    });
                    if (!valid_key) {
                        return toml::fail_at(item, "not a CMake variable",
                                             "feature `{}` enables `{}`: `{}` is not a valid CMake variable name",
                                             feature, text, key);
                    }
                } else if (!is_valid_feature_name(what)) {
                    return toml::fail_at(item, "not a valid feature name",
                                         "feature `{}` enables `{}`: `{}` is not a valid feature name", feature, text,
                                         what);
                }
            } else if (!table->contains(text) && (find_dep(text) == nullptr || !find_dep(text)->optional)) {
                std::vector<std::string> known;
                for (const auto& [name, _] : *table) {
                    if (name != feature) {
                        known.push_back(name);
                    }
                }
                for (const auto& dep : manifest.dependencies) {
                    if (dep.optional) {
                        known.push_back(dep.name);
                    }
                }
                return std::unexpected(with_fix(toml::did_you_mean(item, known))(
                    toml::fail_at(item, "unknown feature",
                                  "feature `{}` enables `{}`, which is neither a feature nor an optional dependency; "
                                  "define it in [features], or remove it",
                                  feature, text)
                        .error()));
            }
            items.push_back(text);
        }
        manifest.features.emplace(feature, std::move(items));
    }
    return {};
}

Result<void> check_dependency_settings(const Manifest& manifest) {
    for (const auto& dep : manifest.build_dependencies) {
        if (dep.optional || dep.is_public || dep.is_external()) {
            return fail("build-dependency `{}` can't be optional, public or a system or vcpkg package: it is a cx "
                        "package whose binaries the build runs",
                        dep.name);
        }
        const auto clash = [&](const std::vector<Dependency>& deps) {
            return std::ranges::contains(deps, dep.name, &Dependency::name);
        };
        if (clash(manifest.dependencies) || clash(manifest.dev_dependencies)) {
            return fail("`{}` is listed in [build-dependencies] and another dependency section; a package used both "
                        "ways is declared once, in [dependencies]",
                        dep.name);
        }
    }
    for (const auto& dep : manifest.dev_dependencies) {
        if (dep.is_public) {
            return fail("dev-dependency `{}` sets `public`, which only applies to [dependencies] (the library's "
                        "interface); remove it",
                        dep.name);
        }
    }
    return {};
}

Result<void> check_dev_overlap(const Manifest& manifest) {
    for (const auto& dep : manifest.dev_dependencies) {
        if (std::ranges::contains(manifest.dependencies, dep.name, &Dependency::name)) {
            return fail("`{}` is listed in both [dependencies] and [dev-dependencies]", dep.name);
        }
    }
    return {};
}

Result<std::vector<GeneratorSpec>> parse_generators(const toml::Value* value) {
    std::vector<GeneratorSpec> out;
    if (value == nullptr) {
        return out;
    }
    if (!value->is_array()) {
        return std::unexpected(with_fix(toml::double_brackets(*value))(
            toml::fail_at(*value, "expected an array of tables",
                          "`generate` must be an array of tables; write `[[generate]]`")
                .error()));
    }
    for (const auto& item : value->as_array()) {
        if (!item.is_table()) {
            return std::unexpected(with_fix(toml::double_brackets(*value))(
                toml::fail_at(*value, "expected an array of tables",
                              "`generate` must be an array of tables; write `[[generate]]`")
                    .error()));
        }
        auto view = TableView::validate(item.as_table(), "generate",
                                        {{"command", Kind::StringArray},
                                         {"inputs", Kind::StringArray},
                                         {"outputs", Kind::StringArray}});
        if (!view) {
            return forward_error(view);
        }
        GeneratorSpec spec{.command = view->strings("command"),
                           .inputs = view->strings("inputs"),
                           .outputs = view->strings("outputs")};
        if (spec.command.empty()) {
            return toml::fail_at(
                item, "needs a `command`",
                "every `[[generate]]` needs a `command`, e.g. `command = [\"protoc\", \"--cpp_out={{out}}\", "
                "\"api.proto\"]`");
        }
        if (spec.outputs.empty()) {
            return toml::fail_at(item, "needs `outputs`",
                                 "`[[generate]]` `{}` needs `outputs`: the files it writes into `{{out}}`",
                                 spec.command.front());
        }
        for (const auto& arg : spec.command) {
            for (const auto& [package, binary] : bin_placeholders(arg)) {
                if (!is_valid_package_name(package) || !is_valid_name(binary)) {
                    return view->fail_at_item(
                        "command", arg, "not a valid `{bin:...}`",
                        "`[[generate]]`: `{{bin:{}/{}}}` must name a build-dependency and one of its binaries", package,
                        binary);
                }
            }
            if (arg.find("{bin:") != std::string::npos && bin_placeholders(arg).empty()) {
                return view->fail_at_item(
                    "command", arg, "not a valid `{bin:...}`",
                    "`[[generate]]`: write `{{bin:<package>/<binary>}}` to run a binary of a build-dependency, "
                    "not `{}`",
                    arg);
            }
        }
        for (const auto& o : spec.outputs) {
            const std::filesystem::path p{o};
            // Not is_absolute(): on Windows `/abs.h` and `C:abs.h` aren't absolute but still escape `{out}`.
            if (p.has_root_path() || o.find("..") != std::string::npos || o.find('{') != std::string::npos) {
                return view->fail_at_item("outputs", o, "not relative to `{out}`",
                                          "`[[generate]]` output `{}` must be a plain path relative to `{{out}}`", o);
            }
        }
        out.push_back(std::move(spec));
    }
    return out;
}

/// `[[resource]]`: which files, where to, and for which programs. The globs are expanded by
/// scan_layout(), which also checks the programs exist.
Result<std::vector<ResourceSpec>> parse_resources(const toml::Value* value) {
    std::vector<ResourceSpec> out;
    if (value == nullptr) {
        return out;
    }
    constexpr std::string_view kArray = "`resource` must be an array of tables; write `[[resource]]`";
    if (!value->is_array()) {
        return std::unexpected(with_fix(toml::double_brackets(*value))(
            toml::fail_at(*value, "expected an array of tables", "{}", kArray).error()));
    }
    for (const auto& item : value->as_array()) {
        if (!item.is_table()) {
            return std::unexpected(with_fix(toml::double_brackets(*value))(
                toml::fail_at(*value, "expected an array of tables", "{}", kArray).error()));
        }
        auto view =
            TableView::validate(item.as_table(), "resource",
                                {{"files", Kind::StringArray}, {"to", Kind::String}, {"targets", Kind::StringArray}});
        if (!view) {
            return forward_error(view);
        }
        ResourceSpec spec{.files = view->strings("files"),
                          .to = view->string("to").value_or("."),
                          .targets = view->strings("targets")};
        if (spec.files.empty()) {
            return toml::fail_at(item, "needs `files`",
                                 "every `[[resource]]` needs `files`, e.g. `files = [\"assets/**\"]`");
        }
        for (const auto& file : spec.files) {
            const std::filesystem::path p{file};
            if (file.empty() || p.has_root_path() || file.find('\\') != std::string::npos ||
                std::ranges::contains(p, std::filesystem::path{".."})) {
                return view->fail_at_item(
                    "files", file, "not a glob inside the package",
                    "`[[resource]]` files `{}` must be a glob relative to the package root, with `/` and "
                    "without `..`",
                    file);
            }
        }
        const std::filesystem::path to{spec.to};
        if (spec.to.empty() || to.has_root_path() || spec.to.find('\\') != std::string::npos ||
            std::ranges::contains(to, std::filesystem::path{".."}) ||
            spec.to.find_first_of("*?[{") != std::string::npos) {
            return view->fail_at(
                "to", "not a relative directory",
                "`[[resource]]` `to = \"{}\"` must be a directory relative to the program's directory, "
                "such as \"assets\" or \".\"",
                spec.to);
        }
        for (const auto& target : spec.targets) {
            const auto colon = target.find(':');
            const auto kind = target.substr(0, colon);
            if (colon == std::string::npos ||
                (kind != "bin" && kind != "example" && kind != "bench" && kind != "test") ||
                colon + 1 == target.size() || target.find_first_of("/\\", colon) != std::string::npos) {
                return view->fail_at_item(
                    "targets", target, "not `<kind>:<name>`",
                    "`[[resource]]` targets `{}` must name a program as `bin:<name>`, `example:<name>`, "
                    "`bench:<name>` or `test:<name>`",
                    target);
            }
        }
        out.push_back(std::move(spec));
    }
    return out;
}

Result<void> parse_toolchain_sections(const TableView& top, Manifest& manifest) {
    if (const auto* tc = top.table("toolchain")) {
        auto parsed = parse_toolchain(*tc, "");
        if (!parsed) {
            return forward_error(parsed);
        }
        manifest.toolchain = std::move(*parsed);
    }
    if (const auto* targets = top.table("target")) {
        for (const auto& [key, value] : *targets) {
            if (!value.is_table()) {
                return toml::fail_at(value, "expected a table", "`target.{}` must be a table", key);
            }
            const auto& table = value.as_table();
            const bool has_dependencies = table.contains("dependencies") || table.contains("dev-dependencies");
            if (manifest.is_virtual && has_dependencies) {
                return fail("`{}` has [workspace] but no [package], so it is a virtual workspace, which can't have "
                            "[target.{}.dependencies]; move them to a member",
                            manifest.manifest_path().string(), key);
            }
            if (cfg::is_cfg(key)) {
                // A condition only selects dependencies; toolchains belong to a triple.
                auto view = TableView::validate(
                    table, std::format("target.{}", toml::format_key(key)),
                    {{"dependencies", Kind::Table}, {"dev-dependencies", Kind::Table}, {"build", Kind::Table}});
                if (!view) {
                    return forward_error(view);
                }
                continue;
            }
            auto parsed = parse_platform(table, key, manifest.root, "", true);
            if (!parsed) {
                return forward_error(parsed);
            }
            // A triple with only dependencies (or firmware settings) doesn't make `--target <triple>` buildable.
            if (std::ranges::any_of(table, [](const auto& kv) {
                    return kv.first != "dependencies" && kv.first != "dev-dependencies" && kv.first != "build";
                })) {
                manifest.platforms.emplace(key, std::move(*parsed));
            }
        }
    }
    return {};
}

/// `[lints]` or `[workspace.lints]`: a level, `deny-warnings`, portable lints by name and
/// `[lints.<compiler>] flags`. Unknown lint names warn, listing the known ones.
Result<LintsSpec> parse_lints_table(const toml::Table& table, std::string_view where) {
    LintsSpec spec;
    for (const auto& [key, value] : table) {
        const auto qualified = std::format("{}.{}", where, key);
        if (key == "level") {
            if (!value.is_string()) {
                return std::unexpected(toml::one_of(value, {"none", "default", "strict", "pedantic"})(
                    fail("`{}` must be a string: \"none\", \"default\", \"strict\" or \"pedantic\"", qualified)
                        .error()));
            }
            auto level = lints::parse_level(value.as_string());
            if (!level) {
                return forward_error(level);
            }
            spec.level = *level;
        } else if (key == "deny-warnings") {
            if (!value.is_bool()) {
                return toml::fail_at(value, "expected `true` or `false`", "`{}` must be `true` or `false`", qualified);
            }
            spec.deny_warnings = value.as_bool();
        } else if (key == "gcc" || key == "clang" || key == "msvc") {
            if (!value.is_table()) {
                return toml::fail_at(value, "expected a table",
                                     "`{0}` must be a table, e.g.\n    [{0}]\n    flags = [\"...\"]", qualified);
            }
            auto view = TableView::validate(value.as_table(), qualified, {{"flags", Kind::StringArray}});
            if (!view) {
                return forward_error(view);
            }
            (key == "gcc"     ? spec.gcc_flags
             : key == "clang" ? spec.clang_flags
                              : spec.msvc_flags) = view->strings("flags");
        } else if (key == "workspace") {
            return fail("`{}` only exists in a member's `[lints]`, as `workspace = true`", qualified);
        } else {
            if (!value.is_string()) {
                return std::unexpected(toml::one_of(value, {"allow", "warn", "deny"})(
                    fail("`{}` must be \"allow\", \"warn\" or \"deny\"", qualified).error()));
            }
            auto setting = lints::parse_setting(key, value.as_string());
            if (!setting) {
                return forward_error(setting);
            }
            if (!lints::is_known(key)) {
                std::string known;
                for (const auto name : lints::known_names()) {
                    known += std::format("{}{}", known.empty() ? "" : ", ", name);
                }
                term::warn(std::format("unknown lint `{}` in `[{}]` (ignored); the portable lints are: {}. Pass "
                                       "other flags with `[{}.gcc]`, `[{}.clang]` or `[{}.msvc]` `flags`",
                                       key, where, known, where, where, where));
                continue;
            }
            spec.lints.insert_or_assign(key, *setting);
        }
    }
    return spec;
}

Result<WorkspaceSpec> parse_workspace(const toml::Table& table, const std::filesystem::path& root) {
    return TableView::validate(table, "workspace",
                               {
                                   {"members", Kind::StringArray},
                                   {"exclude", Kind::StringArray},
                                   {"dependencies", Kind::Table},
                                   {"metadata", Kind::Table},
                                   {"lints", Kind::Table},
                               })
        .and_then([&](const TableView& ws) {
            std::optional<LintsSpec> lints;
            if (const auto* lints_table = ws.table("lints")) {
                auto parsed = parse_lints_table(*lints_table, "workspace.lints");
                if (!parsed) {
                    return Result<WorkspaceSpec>{std::unexpected(parsed.error())};
                }
                lints = std::move(*parsed);
            }
            return parse_dependencies(ws.table("dependencies"), root, "workspace.dependencies")
                .and_then([&](std::vector<Dependency> deps) -> Result<WorkspaceSpec> {
                    for (const auto& dep : deps) {
                        if (dep.optional) {
                            return fail("`workspace.dependencies.{0}` cannot be optional; set `optional = true` "
                                        "where a member uses it: `{0} = {{ workspace = true, optional = true }}`",
                                        dep.name);
                        }
                    }
                    WorkspaceSpec spec{.members = ws.strings("members"),
                                       .exclude = ws.strings("exclude"),
                                       .dependencies = std::move(deps)};
                    if (const auto* metadata = ws.table("metadata")) {
                        spec.metadata = *metadata;
                    }
                    spec.lints = lints;
                    return spec;
                });
        });
}

/// Finds [workspace.dependencies] for a member the first time one of its
/// dependencies says `workspace = true`.
WorkspaceLookup workspace_lookup(const Manifest& manifest) {
    auto cache = std::make_shared<std::optional<Result<WorkspaceSpec>>>();
    return [&manifest, cache]() -> Result<const WorkspaceSpec*> {
        if (manifest.workspace) {
            return &*manifest.workspace;
        }
        if (!*cache) {
            const auto start = manifest.root.parent_path();
            const auto root = find_workspace_root(start);
            if (!root) {
                return fail("the package at `{}` uses `workspace = true`, but no parent directory has a cx.toml "
                            "with [workspace]",
                            manifest.root.string());
            }
            const auto file = (*root / kManifestName).string();
            *cache = fs::read_file(*root / kManifestName).and_then([&](const std::string& text) {
                return toml::parse(text, file)
                    .and_then([&](const toml::Table& doc) {
                        const auto* ws = toml::find(doc, "workspace");
                        return parse_workspace(ws->as_table(), *root)
                            .transform_error(context(std::format("failed to parse `{}`", file)));
                    })
                    // The workspace's file, not the member's that is being parsed.
                    .transform_error(in_source(file, text));
            });
        }
        if (!**cache) {
            return std::unexpected((**cache).error());
        }
        return &***cache;
    };
}

/// `[lints]` of a package: its own table, or `workspace = true` for `[workspace.lints]`. Setting
/// `build.warnings` too would be two answers to one question.
Result<void> parse_lints(const TableView& top, Manifest& manifest, const WorkspaceLookup& workspace) {
    const auto* table = top.table("lints");
    if (table == nullptr) {
        return {};
    }
    if (const auto* build = top.table("build"); build != nullptr && toml::find(*build, "warnings") != nullptr) {
        return fail("`{}` sets both `build.warnings` and `[lints]`; keep `[lints]` and remove `warnings` from "
                    "[build] (`build.warnings = false` is `[lints] level = \"none\"`)",
                    manifest.manifest_path().string());
    }
    if (const auto* inherit = toml::find(*table, "workspace")) {
        if (!inherit->is_bool() || !inherit->as_bool()) {
            return fail("`lints.workspace` can only be `true`; to not use `[workspace.lints]`, set the lints here");
        }
        if (table->size() != 1) {
            return fail("`[lints]` sets `workspace = true`, so its lints come from [workspace.lints]; remove the "
                        "other keys, or remove `workspace = true` and set them all here");
        }
        return workspace().and_then([&](const WorkspaceSpec* spec) -> Result<void> {
            if (!spec->lints) {
                return fail("`[lints]` sets `workspace = true`, but the workspace's cx.toml has no "
                            "[workspace.lints]; add it there");
            }
            manifest.lints = spec->lints;
            return {};
        });
    }
    return parse_lints_table(*table, "lints").transform([&](LintsSpec spec) { manifest.lints = std::move(spec); });
}

/// `[patch.<name>]`.
Result<void> parse_patches(const toml::Table* table, Manifest& manifest) {
    if (table == nullptr) {
        return {};
    }
    for (const auto& [name, value] : *table) {
        const auto where = std::format("patch.{}", name);
        if (!is_valid_package_name(name)) {
            return toml::fail_at_key(
                value, "not a valid package name",
                "`[{}]`: `{}` is not a package name; use letters, digits, `-` and `_`, starting with a letter", where,
                name);
        }
        if (!value.is_table()) {
            return toml::fail_at(value, "expected a table",
                                 "`{0}` must be a table, e.g.\n    [{0}]\n    files = [\"patches/{1}.patch\"]", where,
                                 name);
        }
        auto view = TableView::validate(value.as_table(), where,
                                        {{"files", Kind::StringArray},
                                         {"path", Kind::String},
                                         {"git", Kind::String},
                                         {"tag", Kind::String},
                                         {"branch", Kind::String},
                                         {"rev", Kind::String},
                                         {"version", Kind::String}});
        if (!view) {
            return forward_error(view);
        }
        PatchSpec patch{.name = name, .files = {}, .files_as_written = view->strings("files"), .source = {}};
        const auto path = view->string("path");
        const auto git = view->string("git");
        const auto tag = view->string("tag");
        const auto branch = view->string("branch");
        const auto rev = view->string("rev");
        if (path && git) {
            return view->fail_at_each({"path", "git"}, "keep one of these",
                                      "`[{}]` sets both `path` and `git`; a patch replaces the source with one of them",
                                      where);
        }
        if (path && !patch.files_as_written.empty()) {
            return view->fail_at_each(
                {"path", "files"}, "keep one of these",
                "`[{}]` sets `path` and `files`; a path source is yours to edit, so change it directly "
                "instead of patching it",
                where);
        }
        if (!path && !git && patch.files_as_written.empty()) {
            return toml::fail_at(value, "needs `files`, `path` or `git`",
                                 "`[{}]` needs `files` (diffs to apply), `path` or `git` (a source to use instead)",
                                 where);
        }
        if (!git && (tag || branch || rev)) {
            return view->fail_at_each(
                {"tag", "branch", "rev"}, "needs `git`",
                "`[{}]` sets `tag`/`branch`/`rev` without `git`; add `git = \"<url>\"`, or remove them", where);
        }
        if ((tag ? 1 : 0) + (branch ? 1 : 0) + (rev ? 1 : 0) > 1) {
            return view->fail_at_each({"tag", "branch", "rev"}, "keep one of these",
                                      "`[{}]` may only set one of `tag`, `branch` or `rev`; keep `tag` for a release, "
                                      "`branch` to follow it, or `rev` for one commit",
                                      where);
        }
        if (view->string("version") && !path && !git) {
            return view->fail_at("version", "needs `path` or `git`",
                                 "`[{}]` sets `version`, which only says what a `path` or `git` source provides",
                                 where);
        }
        for (const auto& file : patch.files_as_written) {
            patch.files.push_back((manifest.root / file).lexically_normal());
        }
        if (path || git) {
            Dependency dep;
            dep.name = name;
            if (const auto version = view->string("version")) {
                auto provided = Version::parse(*version);
                if (!provided) {
                    return view->fail_at(
                        "version", "not an exact version",
                        "`{}.version`: {}; write the exact version the source provides (e.g. \"1.2.3\")", where,
                        provided.error().message());
                }
                dep.provided_version = std::move(*provided);
            }
            if (git) {
                dep.kind = Dependency::Kind::Git;
                dep.git = {.url = *git, .tag = tag, .branch = branch, .rev = rev};
            } else {
                dep.kind = Dependency::Kind::Path;
                auto absolute = fs::weakly_canonical(manifest.root / *path);
                if (!absolute) {
                    return forward_error(absolute);
                }
                dep.path.path = std::move(*absolute);
            }
            patch.source = std::move(dep);
        }
        // A replacement source and the root's own git/path declaration would be two answers.
        for (const auto* list : {&manifest.dependencies, &manifest.dev_dependencies, &manifest.build_dependencies}) {
            const auto it = std::ranges::find(*list, name, &Dependency::name);
            if (patch.source && it != list->end() &&
                (it->kind == Dependency::Kind::Git || it->kind == Dependency::Kind::Path)) {
                return toml::fail_at(
                    value, "already replaced in the dependencies",
                    "`{}` is a {} dependency of this package and has a source in `[{}]`; keep one of them", name,
                    it->kind == Dependency::Kind::Git ? "git" : "path", where);
            }
        }
        manifest.patches.insert_or_assign(name, std::move(patch));
    }
    return {};
}

/// With `build = "cmake"`, cx generates none of the package's targets, so the
/// sections that describe them would be silently ignored.
Result<void> check_cmake_build(const TableView& top, const Manifest& manifest) {
    if (!manifest.cmake_build) {
        return {};
    }
    if (manifest.workspace) {
        return fail("`package.build = \"cmake\"` can't be used in a workspace's root; give the CMake project a "
                    "cx.toml of its own");
    }
    for (std::string_view key :
         {"lib", "bin", "example", "bench", "fuzz", "generate", "resource", "build", "build-dependencies"}) {
        if (top.get(key) != nullptr) {
            return fail("`package.build = \"cmake\"`: the package's own CMakeLists.txt builds it, so cx would ignore "
                        "`[{}]`; remove it",
                        key);
        }
    }
    return {};
}

/// `[package.metadata.cx]`: the only part of `metadata` cx reads. Its keys
/// are checked like any other section's; names must be the package's dependencies and
/// features, so a stale opt-out is noticed.
Result<void> parse_metadata_cx(Manifest& manifest) {
    if (!manifest.metadata) {
        return {};
    }
    const auto* cx = toml::find(*manifest.metadata, "cx");
    if (cx == nullptr) {
        return {};
    }
    if (!cx->is_table()) {
        return fail("`package.metadata.cx` must be a table, found {}", cx->type_name());
    }
    return TableView::validate(cx->as_table(), "package.metadata.cx",
                               {{"used-dependencies", Kind::StringArray},
                                {"skip-feature-sets", Kind::Any},
                                {"semver-check-exclude", Kind::StringArray}})
        .and_then([&](const TableView& t) -> Result<void> {
            for (const auto& header : t.strings("semver-check-exclude")) {
                if (!header.starts_with("include/")) {
                    return fail("`package.metadata.cx.semver-check-exclude` lists `{0}`, but only headers in "
                                "`include/` are checked; write their path from the package's root, e.g. "
                                "`include/{1}/testing.hpp`",
                                header, manifest.name);
                }
                manifest.metadata_cx.semver_check_exclude.push_back(header);
            }
            for (const auto& name : t.strings("used-dependencies")) {
                const auto declared = [&](const std::vector<Dependency>& deps) {
                    return std::ranges::contains(deps, name, &Dependency::name);
                };
                if (!declared(manifest.dependencies) && !declared(manifest.dev_dependencies)) {
                    return fail("`package.metadata.cx.used-dependencies` lists `{}`, which is not a dependency of "
                                "`{}`; remove it from the list",
                                name, manifest.name);
                }
                manifest.metadata_cx.used_dependencies.push_back(name);
            }
            const auto* sets = t.get("skip-feature-sets");
            if (sets == nullptr) {
                return {};
            }
            constexpr std::string_view kShape =
                "`package.metadata.cx.skip-feature-sets` must be an array of feature lists, e.g. "
                "`[[\"json\", \"xml\"]]`";
            if (!sets->is_array()) {
                return fail("{}", kShape);
            }
            for (const auto& set : sets->as_array()) {
                if (!set.is_array()) {
                    return fail("{}", kShape);
                }
                std::vector<std::string> features;
                for (const auto& item : set.as_array()) {
                    if (!item.is_string()) {
                        return fail("{}", kShape);
                    }
                    const auto& feature = item.as_string();
                    const bool known = manifest.features.contains(feature) ||
                                       std::ranges::any_of(manifest.dependencies, [&](const Dependency& d) {
                                           return d.optional && d.name == feature;
                                       });
                    if (!known) {
                        return fail("`package.metadata.cx.skip-feature-sets` names the feature `{}`, which `{}` "
                                    "doesn't have",
                                    feature, manifest.name);
                    }
                    features.push_back(feature);
                }
                std::ranges::sort(features);
                features.erase(std::ranges::unique(features).begin(), features.end());
                manifest.metadata_cx.skip_feature_sets.push_back(std::move(features));
            }
            return {};
        });
}

Result<void> parse_virtual(const TableView& top, Manifest& manifest) {
    for (std::string_view key : {"dependencies", "dev-dependencies", "build-dependencies", "build", "features", "lib",
                                 "bin", "example", "bench", "fuzz", "generate", "lints", "dist", "resource"}) {
        if (top.get(key) != nullptr && key == "lints") {
            return fail("`{}` has [workspace] but no [package], so it is a virtual workspace, which can't have "
                        "[lints]; rename it to [workspace.lints] and add `lints.workspace = true` to the members",
                        manifest.manifest_path().string());
        }
        if (top.get(key) != nullptr) {
            return fail("`{}` has [workspace] but no [package], so it is a virtual workspace, which can't have "
                        "[{}]; move it to a member",
                        manifest.manifest_path().string(), key);
        }
    }
    manifest.is_virtual = true;
    return parse_profiles(top.table("profile"), manifest)
        .and_then([&] { return parse_patches(top.table("patch"), manifest); })
        .and_then([&] { return parse_toolchain_sections(top, manifest); })
        .and_then([&] { return parse_target_builds(top, manifest); })
        .and_then([&] { return parse_resolver(top.table("resolver"), manifest); })
        .and_then([&] { return parse_test(top.table("test"), manifest); })
        .and_then([&] { return parse_policy(top.table("policy"), manifest); });
}

/// A manifest for a newer cx stops before anything else is read, so its
/// unknown keys are never reported (they'd only be noise).
Result<void> check_document_cx_version(const toml::Table& doc) {
    const auto* package = toml::find(doc, "package");
    if (package == nullptr || !package->is_table()) {
        return {};
    }
    const auto* required = toml::find(package->as_table(), "cx-version");
    if (required == nullptr || !required->is_string()) {
        return {};
    }
    auto version = parse_cx_version(required->as_string());
    if (!version) {
        return {}; // reported with the rest of [package]
    }
    const auto* name = toml::find(package->as_table(), "name");
    return check_cx_version(name != nullptr && name->is_string() ? name->as_string() : "this package", *version,
                            running_cx_version())
        .transform_error(toml::located(*required, "newer than this cx"));
}

Result<Manifest> parse_document(const toml::Table& doc, Manifest manifest) {
    if (auto too_new = check_document_cx_version(doc); !too_new) {
        return forward_error(too_new);
    }
    return TableView::validate(doc, "",
                               {
                                   {"workspace", Kind::Table},
                                   {"package", Kind::Table},
                                   {"dependencies", Kind::Table},
                                   {"dev-dependencies", Kind::Table},
                                   {"build-dependencies", Kind::Table},
                                   {"build", Kind::Table},
                                   {"features", Kind::Table},
                                   {"profile", Kind::Table},
                                   {"lib", Kind::Table},
                                   {"bin", Kind::Any},
                                   {"example", Kind::Any},
                                   {"bench", Kind::Any},
                                   {"fuzz", Kind::Any},
                                   {"toolchain", Kind::Table},
                                   {"target", Kind::Table},
                                   {"generate", Kind::Any},
                                   {"resolver", Kind::Table},
                                   {"test", Kind::Table},
                                   {"patch", Kind::Table},
                                   {"policy", Kind::Table},
                                   {"lints", Kind::Table},
                                   {"dist", Kind::Table},
                                   {"resource", Kind::Any},
                               })
        .and_then([&](const TableView& top) -> Result<Manifest> {
            if (const auto* ws = top.table("workspace")) {
                auto spec =
                    parse_workspace(*ws, manifest.root).transform_error(top.located("workspace", "in this section"));
                if (!spec) {
                    return forward_error(spec);
                }
                manifest.workspace = std::move(*spec);
                if (top.table("package") == nullptr) {
                    return parse_virtual(top, manifest).transform([&] { return std::move(manifest); });
                }
            }
            const auto workspace = workspace_lookup(manifest);
            return parse_package(top.table("package"), manifest)
                .transform_error(top.located("package", "in this section"))
                .and_then([&] {
                    return parse_dependencies(top.table("dependencies"), manifest.root, "dependencies", workspace);
                })
                .and_then([&](std::vector<Dependency> deps) {
                    manifest.dependencies = std::move(deps);
                    return parse_dependencies(top.table("dev-dependencies"), manifest.root, "dev-dependencies",
                                              workspace);
                })
                .and_then([&](std::vector<Dependency> dev) {
                    manifest.dev_dependencies = std::move(dev);
                    return parse_dependencies(top.table("build-dependencies"), manifest.root, "build-dependencies",
                                              workspace);
                })
                .and_then([&](std::vector<Dependency> build_deps) {
                    manifest.build_dependencies = std::move(build_deps);
                    return parse_platform_dependencies(top, manifest, workspace);
                })
                .and_then([&] { return parse_target_builds(top, manifest); })
                .and_then([&] { return check_dependency_settings(manifest); })
                .and_then([&] {
                    return parse_build(top.table("build"), manifest.build)
                        .transform_error(top.located("build", "in this section"));
                })
                .and_then([&] {
                    return parse_lints(top, manifest, workspace)
                        .transform_error(top.located("lints", "in this section"));
                })
                .and_then([&]() -> Result<void> {
                    // `<header>` as written; anything else is a file of the package.
                    for (const auto& header : manifest.build.precompiled_headers) {
                        const bool angle = header.size() > 2 && header.starts_with('<') && header.ends_with('>');
                        if (!angle && (std::filesystem::path{header}.is_absolute() ||
                                       !fs::is_regular_file(manifest.root / header))) {
                            return fail("`build.precompiled-headers`: `{}` is not a file of the package; write a "
                                        "path relative to `{}`, or a system header as `\"<vector>\"`",
                                        header, manifest.root.string());
                        }
                    }
                    return {};
                })
                .and_then([&] {
                    return parse_features(top.table("features"), manifest)
                        .transform_error(top.located("features", "in this section"));
                })
                .and_then([&] { return parse_metadata_cx(manifest); })
                .and_then([&] {
                    return parse_profiles(top.table("profile"), manifest)
                        .transform_error(top.located("profile", "in this section"));
                })
                .and_then([&] { return parse_toolchain_sections(top, manifest); })
                .and_then([&] {
                    return parse_resolver(top.table("resolver"), manifest)
                        .transform_error(top.located("resolver", "in this section"));
                })
                .and_then([&] {
                    return parse_test(top.table("test"), manifest)
                        .transform_error(top.located("test", "in this section"));
                })
                .and_then([&] {
                    return parse_policy(top.table("policy"), manifest)
                        .transform_error(top.located("policy", "in this section"));
                })
                .and_then([&] {
                    return parse_dist(top.table("dist"), manifest)
                        .transform_error(top.located("dist", "in this section"));
                })
                .and_then([&] {
                    return parse_patches(top.table("patch"), manifest)
                        .transform_error(top.located("patch", "in this section"));
                })
                .and_then([&] {
                    return parse_generators(top.get("generate"))
                        .transform_error(top.located("generate", "in this entry"));
                })
                .and_then([&](std::vector<GeneratorSpec> generators) {
                    manifest.generators = std::move(generators);
                    return parse_resources(top.get("resource"))
                        .transform_error(top.located("resource", "in this entry"));
                })
                .and_then([&](std::vector<ResourceSpec> resources) {
                    manifest.resources = std::move(resources);
                    return parse_lib(top.table("lib"), manifest).transform_error(top.located("lib", "in this section"));
                })
                .and_then([&] {
                    return parse_targets(top.get("bin"), "bin").transform_error(top.located("bin", "in this entry"));
                })
                .and_then([&](std::vector<TargetSpec> bins) {
                    manifest.bins = std::move(bins);
                    return parse_targets(top.get("example"), "example")
                        .transform_error(top.located("example", "in this entry"));
                })
                .and_then([&](std::vector<TargetSpec> examples) {
                    manifest.examples = std::move(examples);
                    return parse_targets(top.get("bench"), "bench")
                        .transform_error(top.located("bench", "in this entry"));
                })
                .and_then([&](std::vector<TargetSpec> benches) {
                    manifest.benches = std::move(benches);
                    return parse_targets(top.get("fuzz"), "fuzz").transform_error(top.located("fuzz", "in this entry"));
                })
                .and_then([&](std::vector<TargetSpec> fuzz) {
                    manifest.fuzz_targets = std::move(fuzz);
                    return check_required_features(manifest);
                })
                .and_then([&] { return check_dev_overlap(manifest); })
                .and_then([&] { return check_cmake_build(top, manifest); })
                .and_then([&]() -> Result<void> {
                    for (const auto& g : manifest.generators) {
                        for (const auto& arg : g.command) {
                            for (const auto& [package, binary] : bin_placeholders(arg)) {
                                if (!std::ranges::contains(manifest.build_dependencies, package, &Dependency::name)) {
                                    return fail("`[[generate]]` runs `{{bin:{}/{}}}`, but `{}` is not in "
                                                "[build-dependencies]; add `{} = \"<version>\"` there",
                                                package, binary, package, package);
                                }
                            }
                        }
                    }
                    return {};
                })
                .transform([&] { return std::move(manifest); });
        });
}

} // namespace

Result<Manifest> load_manifest(const std::filesystem::path& dir) {
    return fs::weakly_canonical(dir)
        .and_then([](std::filesystem::path root) -> Result<Manifest> {
            Manifest manifest;
            manifest.root = std::move(root);
            const auto path = manifest.manifest_path();
            if (!fs::exists(path)) {
                return fail("could not find `{}` in `{}`", kManifestName, manifest.root.string());
            }
            return fs::read_file(path)
                .and_then([&](const std::string& text) {
                    const auto name = path.string();
                    return toml::parse(text, name)
                        .and_then([&](const toml::Table& doc) { return parse_document(doc, std::move(manifest)); })
                        .transform_error(in_source(name, text));
                })
                .transform_error(context(std::format("failed to parse `{}`", path.string())));
        })
        .transform_error(with_kind(ErrorKind::Manifest));
}

Result<Manifest> parse_manifest(std::string_view text, const std::filesystem::path& root) {
    Manifest manifest;
    manifest.root = root;
    return toml::parse(text, kManifestName)
        .and_then([&](const toml::Table& doc) { return parse_document(doc, std::move(manifest)); })
        .transform_error(with_kind(ErrorKind::Manifest));
}

std::string external_source_id(const Dependency& dep) {
    switch (dep.kind) {
    case Dependency::Kind::System: return "system+" + dep.system.package;
    case Dependency::Kind::Vcpkg: return "vcpkg+" + dep.vcpkg.port;
    case Dependency::Kind::Conan: return "conan+" + dep.conan.reference.to_string();
    case Dependency::Kind::Xmake: return "xmake+" + dep.xmake.to_string();
    case Dependency::Kind::Registry:
    case Dependency::Kind::Git:
    case Dependency::Kind::Path: return "";
    }
    return "";
}

std::optional<Version> exact_external_version(const Dependency& dep) {
    std::string text;
    if (dep.kind == Dependency::Kind::Conan) {
        text = dep.conan.reference.version;
    } else if (dep.kind == Dependency::Kind::Xmake && dep.xmake.version) {
        text = *dep.xmake.version;
    } else {
        return std::nullopt;
    }
    // Only plain numbers: a range or a wildcard ("[...]", "5.x", "*") is no exact version.
    const auto core = std::string_view{text}.substr(0, text.find_first_of("-+"));
    const auto dots = std::ranges::count(core, '.');
    if (core.empty() || dots > 2 ||
        !std::ranges::all_of(core, [](char c) { return c == '.' || std::isdigit(static_cast<unsigned char>(c)); })) {
        return std::nullopt;
    }
    std::string padded{core};
    for (auto i = dots; i < 2; ++i) {
        padded += ".0";
    }
    padded += text.substr(core.size());
    auto version = Version::parse(padded);
    return version ? std::optional{std::move(*version)} : std::nullopt;
}

std::string ConanReference::to_string() const {
    auto out = name + "/" + version;
    if (user) {
        out += "@" + *user + "/" + channel.value_or("_");
    }
    return out;
}

Result<ConanReference> parse_conan_reference(std::string_view text) {
    const auto valid_name = [](std::string_view part) {
        return !part.empty() && part.size() <= 101 && std::ranges::all_of(part, [](char c) {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' ||
                   c == '-' || c == '.' || c == '+';
        });
    };
    const auto slash = text.find('/');
    if (slash == std::string_view::npos) {
        return fail("`{}` is not a Conan reference; write `name/version`, e.g. \"openssl/3.3.2\"", text);
    }
    ConanReference out;
    out.name = std::string{text.substr(0, slash)};
    if (!valid_name(out.name)) {
        return fail("`{}` in `{}` is not a Conan package name", out.name, text);
    }
    auto rest = text.substr(slash + 1);
    // A range's brackets may hold spaces (`[>=1.83 <1.87]`); `@` starts user/channel after them.
    std::size_t at = std::string_view::npos;
    int depth = 0;
    for (std::size_t i = 0; i < rest.size(); ++i) {
        if (rest[i] == '[') {
            ++depth;
        } else if (rest[i] == ']') {
            --depth;
        } else if (rest[i] == '@' && depth == 0) {
            at = i;
            break;
        }
    }
    out.version = std::string{rest.substr(0, at)};
    const bool range = out.version.starts_with('[') && out.version.ends_with(']') && out.version.size() > 2;
    if (out.version.empty() || depth != 0 || (!range && !valid_name(out.version))) {
        return fail("`{}` in `{}` is not a Conan version or range (such as \"3.3.2\" or \"[>=1.83 <1.87]\")",
                    out.version, text);
    }
    if (at != std::string_view::npos) {
        const auto user_channel = rest.substr(at + 1);
        const auto second = user_channel.find('/');
        const auto user = user_channel.substr(0, second);
        const auto channel = second == std::string_view::npos ? std::string_view{} : user_channel.substr(second + 1);
        if (!valid_name(user) || (second != std::string_view::npos && !valid_name(channel))) {
            return fail("`{}` in `{}` is not a Conan `@user/channel`", user_channel, text);
        }
        out.user = std::string{user};
        if (second != std::string_view::npos) {
            out.channel = std::string{channel};
        }
    }
    return out;
}

std::string XrepoSpec::to_string() const {
    return version ? name + " " + *version : name;
}

Result<XrepoSpec> parse_xrepo_spec(std::string_view text) {
    std::vector<std::string> words;
    std::string word;
    for (char c : std::string{text} + " ") {
        if (c == ' ' || c == '\t') {
            if (!word.empty()) {
                words.push_back(std::exchange(word, {}));
            }
        } else {
            word += c;
        }
    }
    if (words.empty() || words.size() > 2) {
        return fail("`{}` is not an xrepo package; write `\"name\"` or `\"name version\"`, e.g. \"glfw 3.4\"", text);
    }
    XrepoSpec out{.name = words[0]};
    if (words.size() == 2) {
        out.version = words[1];
    }
    return out;
}

Result<Version> parse_cx_version(std::string_view text) {
    std::array<std::uint64_t, 3> parts{};
    std::size_t count = 0;
    std::string_view rest = text;
    while (true) {
        if (count == parts.size()) {
            return fail("`{}` is not a cx version; write `major.minor` or `major.minor.patch`, such as \"1.2\"", text);
        }
        const auto dot = rest.find('.');
        const auto part = rest.substr(0, dot);
        const auto* end = part.data() + part.size();
        const auto [ptr, ec] = std::from_chars(part.data(), end, parts[count]);
        if (part.empty() || ec != std::errc{} || ptr != end) {
            return fail("`{}` is not a cx version; write `major.minor` or `major.minor.patch`, such as \"1.2\"", text);
        }
        ++count;
        if (dot == std::string_view::npos) {
            break;
        }
        rest = rest.substr(dot + 1);
    }
    if (count < 2) {
        return fail("`{}` is not a cx version; write `major.minor` or `major.minor.patch`, such as \"1.2\"", text);
    }
    return Version{parts[0], parts[1], parts[2], {}, {}};
}

Version running_cx_version() {
    auto version = Version::parse(kVersion);
    return version ? version->release() : Version{};
}

std::string cx_version_text(const Version& version) {
    return version.patch == 0 ? std::format("{}.{}", version.major, version.minor) : version.release().to_string();
}

Result<void> check_test_framework(std::string_view framework, std::string_view where) {
    for (std::string_view known : {"gtest", "catch2", "doctest", "cx", "none"}) {
        if (framework == known) {
            return {};
        }
    }
    return fail("unknown `{} = \"{}\"` (expected \"gtest\", \"catch2\", \"doctest\", \"cx\" or \"none\")", where,
                framework);
}

Result<void> check_cx_version(std::string_view package, const Version& required, const Version& running) {
    if (running >= required) {
        return {};
    }
    return fail("`{}` needs cx {} or newer (this is cx {}); update cx with `cx self update`", package,
                cx_version_text(required), running.to_string());
}

std::pair<Version, std::string> needed_cx_version(const Manifest& m) {
    // Keys and settings added after 1.0, with the cx version that introduced each. Add a
    // line here with every new cx.toml key.
    struct Entry {
        std::string_view key;
        Version version;
        bool used;
    };
    const std::array table{
        Entry{"toolchain.compiler", {1, 1, 0, {}, {}}, m.toolchain.compiler.has_value()},
        Entry{"test.timeout", {1, 1, 0, {}, {}}, m.test.timeout.has_value()},
        Entry{"package.cx-version", {1, 2, 0, {}, {}}, m.cx_version.has_value()},
        Entry{"resolver.incompatible-cx-versions",
              {1, 2, 0, {}, {}},
              m.resolver.incompatible_cx_versions != ResolverSpec::Policy::Fallback},
        Entry{"[[fuzz]]", {1, 2, 0, {}, {}}, !m.fuzz_targets.empty()},
        Entry{"build.precompiled-headers", {1, 2, 0, {}, {}}, !m.build.precompiled_headers.empty()},
        Entry{"build.unity", {1, 2, 0, {}, {}}, m.build.unity},
        Entry{"profile.<name>.unity",
              {1, 2, 0, {}, {}},
              std::ranges::any_of(
                  m.profiles,
                  [](const auto& p) { return p.second.unity.has_value() || p.second.unity_batch_size.has_value(); })},
        Entry{"[patch.<name>]", {1, 2, 0, {}, {}}, !m.patches.empty()},
        Entry{
            "dependencies.<name>.pkg-config",
            {1, 2, 0, {}, {}},
            std::ranges::any_of(m.dependencies, [](const Dependency& d) { return d.system.pkg_config.has_value(); }) ||
                std::ranges::any_of(m.dev_dependencies,
                                    [](const Dependency& d) { return d.system.pkg_config.has_value(); })},
        Entry{"dependencies.<name>.license",
              {1, 2, 0, {}, {}},
              std::ranges::any_of(m.dependencies, [](const Dependency& d) { return d.license.has_value(); }) ||
                  std::ranges::any_of(m.dev_dependencies, [](const Dependency& d) { return d.license.has_value(); })},
        Entry{"[policy]", {1, 3, 0, {}, {}}, m.policy.has_value()},
        Entry{"target.<triple>.cmake-defines",
              {1, 3, 0, {}, {}},
              std::ranges::any_of(m.platforms, [](const auto& p) { return p.second.cmake_defines.has_value(); })},
        Entry{"test.framework", {1, 3, 0, {}, {}}, m.test.framework.has_value() || !m.tests.empty()},
        Entry{"bench.harness",
              {1, 3, 0, {}, {}},
              std::ranges::any_of(m.benches, [](const TargetSpec& t) { return t.harness.has_value(); })},
        Entry{"profile.<name>.reproducible",
              {1, 3, 0, {}, {}},
              std::ranges::any_of(m.profiles, [](const auto& p) { return p.second.reproducible.has_value(); })},
        Entry{"lib.modules", {1, 6, 0, {}, {}}, m.lib_modules.has_value()},
        Entry{"lib.links", {1, 6, 0, {}, {}}, m.links.has_value()},
        Entry{"dependencies.<name>.links",
              {1, 6, 0, {}, {}},
              std::ranges::any_of(std::array{&m.dependencies, &m.dev_dependencies, &m.build_dependencies},
                                  [](const std::vector<Dependency>* list) {
                                      return std::ranges::any_of(
                                          *list, [](const Dependency& d) { return d.links.has_value(); });
                                  })},
        Entry{"package.publish", {1, 6, 0, {}, {}}, !m.publish},
        Entry{"a scoped package name (<scope>/<name>)",
              {1, 6, 0, {}, {}},
              !package_scope(m.name).empty() ||
                  std::ranges::any_of(std::array{&m.dependencies, &m.dev_dependencies, &m.build_dependencies},
                                      [](const std::vector<Dependency>* list) {
                                          return std::ranges::any_of(*list, [](const Dependency& d) {
                                              return !package_scope(d.name).empty();
                                          });
                                      })},
        Entry{"profile.<name>.standard",
              {1, 6, 0, {}, {}},
              std::ranges::any_of(m.profiles, [](const auto& p) { return p.second.standard.has_value(); })},
        Entry{"package.interface-standard", {1, 7, 0, {}, {}}, m.interface_standard.has_value()},
        Entry{"package.c-standard", {1, 7, 0, {}, {}}, m.c_standard.has_value()},
        Entry{"build.c-flags", {1, 7, 0, {}, {}}, !m.build.c_flags.empty()},
        Entry{"build.cxx-flags", {1, 7, 0, {}, {}}, !m.build.cxx_flags.empty()},
        Entry{"profile.<name>.c-flags",
              {1, 7, 0, {}, {}},
              std::ranges::any_of(m.profiles, [](const auto& p) { return !p.second.c_flags.empty(); })},
        Entry{"profile.<name>.cxx-flags",
              {1, 7, 0, {}, {}},
              std::ranges::any_of(m.profiles, [](const auto& p) { return !p.second.cxx_flags.empty(); })},
        Entry{"package.metadata", {1, 3, 0, {}, {}}, m.metadata.has_value()},
        Entry{"package.build", {1, 3, 0, {}, {}}, m.cmake_build},
        Entry{"dependencies.<name>.conan",
              {1, 3, 0, {}, {}},
              std::ranges::any_of(m.dependencies,
                                  [](const Dependency& d) { return d.kind == Dependency::Kind::Conan; }) ||
                  std::ranges::any_of(m.dev_dependencies,
                                      [](const Dependency& d) { return d.kind == Dependency::Kind::Conan; })},
        Entry{"dependencies.<name>.xmake",
              {1, 3, 0, {}, {}},
              std::ranges::any_of(m.dependencies,
                                  [](const Dependency& d) { return d.kind == Dependency::Kind::Xmake; }) ||
                  std::ranges::any_of(m.dev_dependencies,
                                      [](const Dependency& d) { return d.kind == Dependency::Kind::Xmake; })},
        Entry{"workspace.metadata", {1, 3, 0, {}, {}}, m.workspace && m.workspace->metadata.has_value()},
        Entry{"build.backend", {1, 4, 0, {}, {}}, m.build.backend.has_value()},
        Entry{"package.usage", {1, 4, 0, {}, {}}, m.usage.has_value()},
        Entry{"build.cuda", {1, 4, 0, {}, {}}, m.build.cuda.has_value()},
        Entry{"build.hip", {1, 4, 0, {}, {}}, m.build.hip.has_value()},
        Entry{"build.sycl", {1, 4, 0, {}, {}}, m.build.sycl.has_value()},
        Entry{"package.freestanding", {1, 4, 0, {}, {}}, m.freestanding},
        Entry{"target.<platform>.build", {1, 4, 0, {}, {}}, !m.target_builds.empty()},
        Entry{"target.<triple>.static",
              {1, 4, 0, {}, {}},
              std::ranges::any_of(m.platforms, [](const auto& p) { return p.second.static_link.has_value(); })},
        Entry{"[lints]", {1, 4, 0, {}, {}}, m.lints.has_value()},
        Entry{"resolver.constraints", {1, 4, 0, {}, {}}, !m.resolver.constraints.empty()},
        Entry{"resolver.overrides", {1, 4, 0, {}, {}}, !m.resolver.overrides.empty()},
        Entry{"workspace.lints", {1, 4, 0, {}, {}}, m.workspace && m.workspace->lints.has_value()},
        Entry{"resolver.exclude-newer", {1, 5, 0, {}, {}}, m.resolver.exclude_newer.has_value()},
        Entry{"resolver.cooldown", {1, 5, 0, {}, {}}, m.resolver.cooldown.has_value()},
        Entry{"[dist]", {1, 5, 0, {}, {}}, m.dist.has_value()},
        Entry{"[[resource]]", {1, 5, 0, {}, {}}, !m.resources.empty()},
        Entry{"build.module-scan", {1, 5, 0, {}, {}}, m.build.module_scan.has_value()},
        Entry{"build.c/build.cpp", {1, 5, 0, {}, {}}, m.build_script_file().has_value()},
    };
    std::pair<Version, std::string> out{Version{1, 0, 0, {}, {}}, ""};
    for (const auto& entry : table) {
        if (entry.used && entry.version > out.first) {
            out = {entry.version, std::string{entry.key}};
        }
    }
    return out;
}

LintsSpec effective_lints(const Manifest& manifest) {
    if (manifest.lints) {
        return *manifest.lints;
    }
    return LintsSpec{.level = manifest.build.warnings ? LintsSpec::Level::Default : LintsSpec::Level::None};
}

bool is_known_standard(Language language, int standard) {
    constexpr std::array kCxx{98, 11, 14, 17, 20, 23, 26};
    constexpr std::array kC{90, 99, 11, 17, 23};
    return language == Language::Cxx ? std::ranges::contains(kCxx, standard) : std::ranges::contains(kC, standard);
}

int standard_year(Language language, int standard) {
    if (language == Language::Cxx) {
        return standard == 98 ? 1998 : 2000 + standard;
    }
    return standard >= 80 ? 1900 + standard : 2000 + standard;
}

std::vector<std::pair<std::string, std::string>> bin_placeholders(std::string_view text) {
    std::vector<std::pair<std::string, std::string>> out;
    for (std::size_t pos = text.find("{bin:"); pos != std::string_view::npos; pos = text.find("{bin:", pos + 1)) {
        const auto end = text.find('}', pos);
        if (end == std::string_view::npos) {
            break;
        }
        const auto inner = text.substr(pos + 5, end - pos - 5);
        if (const auto split = split_package_item(inner)) {
            out.emplace_back(std::string{split->first}, std::string{split->second});
        }
    }
    return out;
}

bool Manifest::has_build_scripts() const {
    return !generators.empty() || fs::is_regular_file(root / "build.cmake") || build_script_file().has_value();
}

std::optional<std::filesystem::path> Manifest::build_script_file() const {
    for (std::string_view file_name : {"build.c", "build.cc", "build.cpp", "build.cxx"}) {
        if (const auto file = root / file_name; fs::is_regular_file(file)) {
            return file;
        }
    }
    return std::nullopt;
}

bool is_valid_triple(std::string_view triple) {
    return !triple.empty() && std::ranges::all_of(triple, [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' ||
               c == '.';
    });
}

Result<ToolchainSpec> parse_toolchain(const toml::Table& table, std::string_view where) {
    return TableView::validate(
               table, "toolchain",
               {{"cc", Kind::String}, {"cxx", Kind::String}, {"min-version", Kind::String}, {"compiler", Kind::String}},
               where.empty() ? "manifest" : "config", where)
        .and_then([&](const TableView& t) -> Result<ToolchainSpec> {
            ToolchainSpec out{.cc = t.string("cc"),
                              .cxx = t.string("cxx"),
                              .min_version = t.string("min-version"),
                              .compiler = t.string("compiler"),
                              .compiler_origin = where.empty() ? std::string{"cx.toml"} : std::string{where}};
            if (out.compiler) {
                if (auto spec = compilers::parse_spec(*out.compiler); !spec) {
                    return t.fail_at("compiler", "not a known compiler", "`toolchain.compiler`: {}",
                                     spec.error().message());
                }
                if (out.cc || out.cxx) {
                    return t.fail_at_each({"compiler", "cc", "cxx"}, "keep one of these",
                                          "`toolchain.compiler` picks both compilers, so it can't be set together with "
                                          "`toolchain.{}`; remove one of them",
                                          out.cc ? "cc" : "cxx");
                }
            }
            if (out.min_version) {
                const bool numeric = !out.min_version->empty() && std::ranges::all_of(*out.min_version, [](char c) {
                    return (c >= '0' && c <= '9') || c == '.';
                });
                if (!numeric) {
                    return t.fail_at("min-version", "not a version",
                                     "`toolchain.min-version` must be a version like \"18\" or \"14.2\"");
                }
            }
            return out;
        });
}

std::string dependency_section(const Dependency& dep, bool dev) {
    const std::string_view section = dev ? "dev-dependencies" : "dependencies";
    if (!dep.platform) {
        return std::string{section};
    }
    return std::format("target.{}.{}", toml::format_key(*dep.platform), section);
}

Result<PlatformSpec> parse_platform(const toml::Table& table, std::string_view triple,
                                    const std::filesystem::path& base, std::string_view where, bool in_manifest) {
    if (!is_valid_triple(triple)) {
        return fail("invalid target `{}`: use letters, digits, `-`, `_` and `.` (e.g. `aarch64-linux-gnu`)", triple);
    }
    const auto context = std::format("target.{}", triple);
    const auto what = where.empty() ? "manifest" : "config";
    auto validated = in_manifest ? TableView::validate(table, context,
                                                       {{"cmake-toolchain-file", Kind::String},
                                                        {"sysroot", Kind::String},
                                                        {"runner", Kind::Any},
                                                        {"cc", Kind::String},
                                                        {"cxx", Kind::String},
                                                        {"cmake-defines", Kind::Table},
                                                        {"static", Kind::Bool},
                                                        {"dependencies", Kind::Table},
                                                        {"dev-dependencies", Kind::Table},
                                                        {"build", Kind::Table}},
                                                       what, where)
                                 : TableView::validate(table, context,
                                                       {{"cmake-toolchain-file", Kind::String},
                                                        {"sysroot", Kind::String},
                                                        {"runner", Kind::Any},
                                                        {"cc", Kind::String},
                                                        {"cxx", Kind::String},
                                                        {"cmake-defines", Kind::Table},
                                                        {"static", Kind::Bool}},
                                                       what, where);
    return std::move(validated).and_then([&](const TableView& t) -> Result<PlatformSpec> {
            const auto absolute = [&](const std::optional<std::string>& p) -> std::optional<std::filesystem::path> {
                if (!p) {
                    return std::nullopt;
                }
                const std::filesystem::path path{*p};
                return path.is_absolute() || base.empty() ? path : (base / path).lexically_normal();
            };
            PlatformSpec out{.toolchain_file = absolute(t.string("cmake-toolchain-file")),
                             .sysroot = absolute(t.string("sysroot")),
                             .runner = std::nullopt,
                             .cc = t.string("cc"),
                             .cxx = t.string("cxx"),
                             .static_link = t.boolean("static")};
            // `runner` is a command line, as one string ("qemu-aarch64 -L /x") or as a list.
            if (const auto* runner = t.get("runner")) {
                std::vector<std::string> argv;
                if (runner->is_string()) {
                    for (auto part : runner->as_string() | std::views::split(' ')) {
                        if (!std::ranges::empty(part)) {
                            argv.emplace_back(part.begin(), part.end());
                        }
                    }
                } else if (runner->is_array()) {
                    for (const auto& item : runner->as_array()) {
                        if (!item.is_string()) {
                            return t.fail_at("runner", "expected strings",
                                             "`{}.runner` must be a string or a list of strings", context);
                        }
                        argv.push_back(item.as_string());
                    }
                }
                if (argv.empty()) {
                    return t.fail_at("runner", "expected a command",
                                     "`{}.runner` must be a command, e.g. \"qemu-aarch64 -L /opt/sysroot\"", context);
                }
                out.runner = std::move(argv);
            }
            // `cmake-defines = { ANDROID_ABI = "arm64-v8a" }`: strings, numbers or booleans.
            if (const auto* defines = t.table("cmake-defines")) {
                std::map<std::string, std::string> values;
                for (const auto& [key, value] : *defines) {
                    const bool valid_key = !key.empty() && std::ranges::all_of(key, [](char c) {
                        return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_';
                    });
                    if (!valid_key) {
                        return fail("`{}.cmake-defines`: `{}` is not a CMake variable name", context, key);
                    }
                    if (value.is_string()) {
                        values.emplace(key, value.as_string());
                    } else if (value.is_integer()) {
                        values.emplace(key, std::to_string(value.as_integer()));
                    } else if (value.is_bool()) {
                        values.emplace(key, value.as_bool() ? "ON" : "OFF");
                    } else {
                        return fail("`{}.cmake-defines.{}` must be a string, a number or a boolean", context, key);
                    }
                }
                out.cmake_defines = std::move(values);
            }
            return out;
        });
}

std::optional<std::filesystem::path> find_workspace_root(const std::filesystem::path& start) {
    auto dir = fs::absolute(start);
    if (!dir) {
        return std::nullopt;
    }
    for (auto current = *dir;; current = current.parent_path()) {
        if (fs::is_regular_file(current / kManifestName)) {
            // A cx.toml that doesn't parse is reported when it is loaded, not here.
            if (auto doc = toml::parse_file(current / kManifestName); doc && toml::find(*doc, "workspace") != nullptr &&
                                                                          toml::find(*doc, "workspace")->is_table()) {
                return current;
            }
        }
        if (!current.has_parent_path() || current.parent_path() == current) {
            return std::nullopt;
        }
    }
}

std::optional<std::filesystem::path> find_project_root(const std::filesystem::path& start) {
    auto dir = fs::absolute(start);
    if (!dir) {
        return std::nullopt;
    }
    for (auto current = *dir;; current = current.parent_path()) {
        if (fs::exists(current / kManifestName)) {
            return current;
        }
        if (!current.has_parent_path() || current.parent_path() == current) {
            return std::nullopt;
        }
    }
}

} // namespace cx

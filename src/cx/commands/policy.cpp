/**
 * @file policy.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Checking packages against `[policy]` (roadmap 53).
 */
#include "cx/commands/policy.hpp"

#include "cx/formats/spdx.hpp"
#include "cx/formats/toml.hpp"
#include "cx/resolve/semver.hpp"
#include "cx/resolve/version_set.hpp"
#include "cx/support/fs.hpp"

#include <algorithm>
#include <filesystem>
#include <format>
#include <set>
#include <tuple>

namespace cx::policy {
namespace {

/// The table to add to cx.toml to allow a package anyway.
std::string exception_toml(std::string_view package, std::string_view key, std::string_view value) {
    return std::format("[[policy.exception]]\npackage = {}\n{} = {}\nreason = \"...\"\n", toml::quote(package), key,
                       toml::quote(value));
}

/// `path+../x` leaves the workspace; `path+third_party/x` doesn't.
bool path_inside_workspace(std::string_view source) {
    if (!source.starts_with("path+")) {
        return false;
    }
    const std::filesystem::path relative{std::string{source.substr(5)}};
    return !relative.is_absolute() &&
           std::ranges::none_of(relative.lexically_normal(), [](const auto& part) { return part == ".."; });
}

/// The license text compared with an exception's: normalized when it parses.
std::string normalized(const std::string& license) {
    auto parsed = spdx::parse(license);
    return parsed ? spdx::to_string(**parsed) : license;
}

} // namespace

bool denies(std::string_view entry, std::string_view name, const std::optional<std::string>& version) {
    const auto at = entry.find('@');
    if (entry.substr(0, at) != name) {
        return false;
    }
    if (at == std::string_view::npos) {
        return true;
    }
    if (!version) {
        return false;
    }
    auto set = VersionSet::parse_requirement(entry.substr(at + 1));
    auto parsed = Version::parse(*version);
    return set && parsed && set->contains(*parsed);
}

Report check(const PolicySpec& spec, const std::vector<sbom::Component>& components,
             const std::vector<std::string>& members) {
    Report report;
    std::set<std::size_t> used;
    // The exception for a package that allows `matches`, marking it used.
    const auto excepted = [&](const std::string& package, const auto& matches) {
        for (std::size_t i = 0; i < spec.exceptions.size(); ++i) {
            const auto& e = spec.exceptions[i];
            if (e.package == package && matches(e)) {
                used.insert(i);
                return true;
            }
        }
        return false;
    };
    for (const auto& c : components) {
        if (std::ranges::contains(members, c.name) || (!spec.dev && c.scope != sbom::Scope::Normal)) {
            continue;
        }
        ++report.checked;
        const auto add = [&](Violation::Kind kind, std::string reason, bool warning, std::string exception) {
            report.violations.push_back({.kind = kind,
                                         .package = c.name,
                                         .version = c.version,
                                         .scope = c.scope,
                                         .reason = std::move(reason),
                                         .warning = warning,
                                         .exception = std::move(exception)});
        };
        const auto any_license = [](const PolicyException& e) { return !e.license && !e.source; };

        // Licenses.
        if (!c.license) {
            if (spec.unlicensed != PolicySpec::Unlicensed::Allow && !excepted(c.name, any_license)) {
                add(Violation::Kind::Unlicensed,
                    "has no license; set `license = \"<SPDX expression>\"` on its declaration in cx.toml, or have its "
                    "maintainers add one",
                    spec.unlicensed == PolicySpec::Unlicensed::Warn,
                    std::format("[[policy.exception]]\npackage = {}\nreason = \"...\"\n", toml::quote(c.name)));
            }
        } else if (auto parsed = spdx::parse(*c.license); !parsed) {
            if (!excepted(c.name, any_license)) {
                add(Violation::Kind::InvalidLicense, parsed.error().message(), false, {});
            }
        } else if (spec.licenses && !spdx::allowed(**parsed, *spec.licenses)) {
            const auto text = spdx::to_string(**parsed);
            const bool allowed = excepted(c.name, [&](const PolicyException& e) {
                return any_license(e) || (e.license && normalized(*e.license) == text);
            });
            if (!allowed) {
                std::string names;
                for (const auto& license : spdx::disallowed(**parsed, *spec.licenses)) {
                    names += (names.empty() ? "`" : ", `") + license + "`";
                }
                add(Violation::Kind::License,
                    std::format("is licensed `{}`, and `policy.licenses` doesn't allow {}", text, names), false,
                    exception_toml(c.name, "license", text));
            }
        }

        // Sources: packages from the environment have none, and the workspace's own paths always pass.
        if (spec.sources && !c.source.empty() && !path_inside_workspace(c.source)) {
            const bool matches = std::ranges::any_of(
                *spec.sources, [&](const std::string& glob) { return fs::glob_match(glob, c.source); });
            const bool allowed = matches || excepted(c.name, [&](const PolicyException& e) {
                                     return any_license(e) || (e.source && fs::glob_match(*e.source, c.source));
                                 });
            if (!allowed) {
                add(Violation::Kind::Source,
                    std::format("comes from `{}`, which `policy.sources` doesn't allow", c.source), false,
                    exception_toml(c.name, "source", c.source));
            }
        }

        // Denied packages: exceptions don't apply; take the entry out of `deny` instead.
        for (const auto& entry : spec.deny) {
            if (denies(entry, c.name, c.version)) {
                add(Violation::Kind::Denied, std::format("is denied by `policy.deny` entry `{}`", entry), false, {});
            }
        }
    }
    for (std::size_t i = 0; i < spec.exceptions.size(); ++i) {
        if (!used.contains(i)) {
            report.unused_exceptions.push_back(spec.exceptions[i].package);
        }
    }
    std::ranges::stable_sort(report.violations, {}, [](const Violation& v) { return std::tie(v.package, v.kind); });
    return report;
}

} // namespace cx::policy

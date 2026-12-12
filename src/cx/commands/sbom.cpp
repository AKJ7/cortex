/**
 * @file sbom.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief CycloneDX 1.6 and SPDX 2.3 JSON documents from a `Resolution`.
 */
#include "cx/commands/sbom.hpp"

#include "cx/formats/json.hpp"
#include "cx/formats/sha256.hpp"
#include "cx/resolve/lockfile.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <format>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace cx::sbom {
namespace {

/// Percent-encodes a purl part, keeping what the purl specification leaves readable.
std::string encode(std::string_view text) {
    std::string out;
    for (const char c : text) {
        const auto u = static_cast<unsigned char>(c);
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '-' ||
            c == '_' || c == '~' || c == ':' || c == '/') {
            out += c;
        } else {
            out += std::format("%{:02X}", static_cast<unsigned>(u));
        }
    }
    return out;
}

/// `pkg:<type>/<name>[@<version>][?k=v&...]`, with the qualifiers sorted by key.
std::string make_purl(std::string_view type, std::string_view name, const std::optional<std::string>& version,
                      std::map<std::string, std::string> qualifiers = {}) {
    auto out = std::format("pkg:{}/{}", type, name);
    if (version) {
        out += "@" + encode(*version);
    }
    char separator = '?';
    for (const auto& [key, value] : qualifiers) {
        out += std::format("{}{}={}", separator, key, encode(value));
        separator = '&';
    }
    return out;
}

/// "owner/repo" of a GitHub URL (https, ssh or scp-like), else nullopt.
std::optional<std::string> github_path(std::string_view url) {
    for (const std::string_view prefix : {"https://github.com/", "http://github.com/", "ssh://git@github.com/",
                                          "git@github.com:", "git://github.com/"}) {
        if (!url.starts_with(prefix)) {
            continue;
        }
        auto rest = url.substr(prefix.size());
        if (rest.ends_with("/")) {
            rest.remove_suffix(1);
        }
        if (rest.ends_with(".git")) {
            rest.remove_suffix(4);
        }
        const auto slash = rest.find('/');
        if (slash == std::string_view::npos || slash == 0 || slash + 1 == rest.size() ||
            rest.find('/', slash + 1) != std::string_view::npos) {
            return std::nullopt;
        }
        std::string lowered{rest};
        std::ranges::transform(lowered, lowered.begin(),
                               [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; });
        return lowered;
    }
    return std::nullopt;
}

/// "1970-01-01T00:00:00Z" for a Unix time (UTC, proleptic Gregorian calendar).
std::string iso_time(std::int64_t epoch) {
    const std::int64_t days = (epoch >= 0 ? epoch : epoch - 86399) / 86400;
    const std::int64_t secs = epoch - days * 86400;
    // Howard Hinnant's civil_from_days.
    const std::int64_t z = days + 719468;
    const std::int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    const std::int64_t doe = z - era * 146097;
    const std::int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const std::int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const std::int64_t mp = (5 * doy + 2) / 153;
    const std::int64_t day = doy - (153 * mp + 2) / 5 + 1;
    const std::int64_t month = mp < 10 ? mp + 3 : mp - 9;
    const std::int64_t year = yoe + era * 400 + (month <= 2 ? 1 : 0);
    return std::format("{:04}-{:02}-{:02}T{:02}:{:02}:{:02}Z", year, month, day, secs / 3600, secs % 3600 / 60,
                       secs % 60);
}

/// A UUID (version 8: custom) from the lockfile and the root, so the same lockfile
/// gives the same serial number.
std::string serial(const Resolution& res) {
    auto hex = sha256_hex(std::format("{}\n{}\n{}", res.root.name, res.root.version, serialize_lockfile(res.lockfile)));
    hex[12] = '8';
    hex[16] = "89ab"[static_cast<std::size_t>(hex[16] - (hex[16] >= 'a' ? 'a' - 10 : '0')) % 4];
    return std::format("{}-{}-{}-{}-{}", hex.substr(0, 8), hex.substr(8, 4), hex.substr(12, 4), hex.substr(16, 4),
                       hex.substr(20, 12));
}

std::string_view origin_of(const Dependency& dep) {
    switch (dep.kind) {
    case Dependency::Kind::Registry: return "registry";
    case Dependency::Kind::Git: return "git";
    case Dependency::Kind::Path: return "path";
    case Dependency::Kind::System: return "system";
    case Dependency::Kind::Vcpkg: return "vcpkg";
    case Dependency::Kind::Conan: return "conan";
    case Dependency::Kind::Xmake: return "xmake";
    }
    return "path";
}

/// Everything reachable from `start` through normal dependency edges.
std::set<std::string> closure(const Resolution& res, const std::vector<std::string>& start) {
    std::set<std::string> seen;
    std::vector<std::string> todo(start.begin(), start.end());
    while (!todo.empty()) {
        auto name = std::move(todo.back());
        todo.pop_back();
        if (!seen.insert(name).second) {
            continue;
        }
        if (const auto* p = res.find(name)) {
            todo.insert(todo.end(), p->dependencies.begin(), p->dependencies.end());
        }
    }
    return seen;
}

/// The SPDX id of a package: `.` can't be in package names, so it stands in for `_`.
std::string spdx_id(std::string_view name) {
    std::string id = "SPDXRef-Package-";
    for (const char c : name) {
        id += c == '_' ? '.' : c;
    }
    return id;
}

json::Value cyclonedx(const Resolution& res, const Options& options, const std::vector<Component>& list) {
    json::Object root_component{
        {"type", "application"}, {"bom-ref", res.root.name}, {"name", res.root.name}, {"version", res.root.version}};
    if (res.root.license) {
        root_component.emplace_back("licenses", json::Array{json::Object{{"expression", *res.root.license}}});
    }
    root_component.emplace_back("purl", make_purl("generic", res.root.name, res.root.version));

    json::Object metadata;
    if (options.epoch) {
        metadata.emplace_back("timestamp", iso_time(*options.epoch));
    }
    metadata.emplace_back(
        "tools",
        json::Object{{"components", json::Array{json::Object{
                                        {"type", "application"}, {"name", "cx"}, {"version", options.tool_version}}}}});
    metadata.emplace_back("component", std::move(root_component));

    json::Array components;
    std::set<std::string> listed;
    for (const auto& c : list) {
        listed.insert(c.name);
        json::Object o{{"type", "library"}, {"bom-ref", c.name}, {"name", c.name}};
        if (c.version) {
            o.emplace_back("version", *c.version);
        }
        o.emplace_back("scope", c.scope == Scope::Normal ? "required" : "excluded");
        if (c.license) {
            o.emplace_back("licenses", json::Array{json::Object{{"expression", *c.license}}});
        }
        if (c.sha256) {
            o.emplace_back("hashes", json::Array{json::Object{{"alg", "SHA-256"}, {"content", *c.sha256}}});
        }
        o.emplace_back("purl", c.purl);
        if (c.vcs_url) {
            o.emplace_back("externalReferences", json::Array{json::Object{{"type", "vcs"}, {"url", *c.vcs_url}}});
        }
        json::Array properties;
        const auto property = [&](std::string_view name, std::string value) {
            properties.emplace_back(json::Object{{"name", name}, {"value", std::move(value)}});
        };
        property("cx:origin", c.origin);
        if (!c.source.empty()) {
            property("cx:source", c.source);
        }
        if (c.commit) {
            property("cx:commit", *c.commit);
        }
        if (c.scope != Scope::Normal) {
            property("cx:dependency-kind", c.scope == Scope::Dev ? "dev" : "build");
        }
        if (c.from_environment) {
            property("cx:provided-by", "environment");
        }
        o.emplace_back("properties", std::move(properties));
        components.emplace_back(std::move(o));
    }

    const auto refs = [&](std::vector<std::string> names) {
        std::erase_if(names, [&](const std::string& n) { return !listed.contains(n); });
        std::ranges::sort(names);
        names.erase(std::unique(names.begin(), names.end()), names.end());
        return json::strings(names);
    };
    json::Array dependencies;
    auto root_deps = res.root_dependencies;
    if (options.include_dev) {
        root_deps.insert(root_deps.end(), res.root_dev_dependencies.begin(), res.root_dev_dependencies.end());
        root_deps.insert(root_deps.end(), res.root_build_dependencies.begin(), res.root_build_dependencies.end());
    }
    dependencies.emplace_back(json::Object{{"ref", res.root.name}, {"dependsOn", refs(root_deps)}});
    for (const auto& c : list) {
        dependencies.emplace_back(json::Object{{"ref", c.name}, {"dependsOn", refs(c.dependencies)}});
    }

    json::Object doc{{"bomFormat", "CycloneDX"},
                     {"specVersion", "1.6"},
                     {"serialNumber", "urn:uuid:" + serial(res)},
                     {"version", 1},
                     {"metadata", std::move(metadata)},
                     {"components", std::move(components)},
                     {"dependencies", std::move(dependencies)}};
    if (!options.vulnerabilities.empty()) {
        auto sorted = options.vulnerabilities;
        std::ranges::sort(sorted, {}, [](const Vulnerability& v) { return std::pair{v.package, v.id}; });
        json::Array vulnerabilities;
        for (const auto& v : sorted) {
            json::Object o{{"bom-ref", std::format("{}/{}", v.id, v.package)}, {"id", v.id}, {"description", v.title}};
            auto detail = "affected: " + v.affected;
            if (!v.patched.empty()) {
                detail += "; patched: " + v.patched;
            }
            o.emplace_back("detail", detail);
            if (v.url) {
                o.emplace_back("advisories", json::Array{json::Object{{"url", *v.url}}});
            }
            o.emplace_back("affects", json::Array{json::Object{{"ref", v.package}}});
            vulnerabilities.emplace_back(std::move(o));
        }
        doc.emplace_back("vulnerabilities", std::move(vulnerabilities));
    }
    return doc;
}

json::Value spdx(const Resolution& res, const Options& options, const std::vector<Component>& list) {
    const auto root_id = spdx_id(res.root.name);
    json::Array packages;
    packages.emplace_back(json::Object{
        {"name", res.root.name},
        {"SPDXID", root_id},
        {"versionInfo", res.root.version},
        {"downloadLocation", "NOASSERTION"},
        {"filesAnalyzed", false},
        {"licenseConcluded", "NOASSERTION"},
        {"licenseDeclared", res.root.license.value_or("NOASSERTION")},
        {"copyrightText", "NOASSERTION"},
        {"externalRefs",
         json::Array{json::Object{{"referenceCategory", "PACKAGE-MANAGER"},
                                  {"referenceType", "purl"},
                                  {"referenceLocator", make_purl("generic", res.root.name, res.root.version)}}}},
    });
    std::set<std::string> listed;
    for (const auto& c : list) {
        listed.insert(c.name);
        json::Object o{{"name", c.name}, {"SPDXID", spdx_id(c.name)}};
        if (c.version) {
            o.emplace_back("versionInfo", *c.version);
        }
        o.emplace_back("downloadLocation",
                       c.vcs_url && c.commit ? std::format("git+{}@{}", *c.vcs_url, *c.commit) : "NOASSERTION");
        o.emplace_back("filesAnalyzed", false);
        o.emplace_back("licenseConcluded", "NOASSERTION");
        o.emplace_back("licenseDeclared", c.license.value_or("NOASSERTION"));
        o.emplace_back("copyrightText", "NOASSERTION");
        if (c.sha256) {
            o.emplace_back("checksums",
                           json::Array{json::Object{{"algorithm", "SHA256"}, {"checksumValue", *c.sha256}}});
        }
        o.emplace_back("externalRefs", json::Array{json::Object{{"referenceCategory", "PACKAGE-MANAGER"},
                                                                {"referenceType", "purl"},
                                                                {"referenceLocator", c.purl}}});
        if (c.from_environment) {
            o.emplace_back("comment", "Found with find_package(): provided by the environment, so cx can't know "
                                      "its version");
        }
        packages.emplace_back(std::move(o));
    }

    // (element, type, related element), sorted so the output is stable.
    std::set<std::tuple<std::string, std::string, std::string>> relations;
    relations.emplace("SPDXRef-DOCUMENT", "DESCRIBES", root_id);
    const auto add = [&](const std::vector<std::string>& names, auto&& relate) {
        for (const auto& n : names) {
            if (listed.contains(n)) {
                relate(n);
            }
        }
    };
    add(res.root_dependencies, [&](const std::string& n) { relations.emplace(root_id, "DEPENDS_ON", spdx_id(n)); });
    if (options.include_dev) {
        add(res.root_dev_dependencies,
            [&](const std::string& n) { relations.emplace(spdx_id(n), "DEV_DEPENDENCY_OF", root_id); });
        add(res.root_build_dependencies,
            [&](const std::string& n) { relations.emplace(spdx_id(n), "BUILD_DEPENDENCY_OF", root_id); });
    }
    for (const auto& c : list) {
        add(c.dependencies,
            [&](const std::string& n) { relations.emplace(spdx_id(c.name), "DEPENDS_ON", spdx_id(n)); });
    }
    json::Array relationships;
    for (const auto& [element, type, related] : relations) {
        relationships.emplace_back(
            json::Object{{"spdxElementId", element}, {"relationshipType", type}, {"relatedSpdxElement", related}});
    }

    return json::Object{
        {"spdxVersion", "SPDX-2.3"},
        {"dataLicense", "CC0-1.0"},
        {"SPDXID", "SPDXRef-DOCUMENT"},
        {"name", std::format("{}-{}", res.root.name, res.root.version)},
        {"documentNamespace",
         std::format("https://spdx.org/spdxdocs/{}-{}-{}", res.root.name, res.root.version, serial(res))},
        // SPDX requires a creation time: without SOURCE_DATE_EPOCH, the Unix epoch keeps it reproducible.
        {"creationInfo", json::Object{{"created", iso_time(options.epoch.value_or(0))},
                                      {"creators", json::strings({"Tool: cx-" + options.tool_version})}}},
        {"packages", std::move(packages)},
        {"relationships", std::move(relationships)},
    };
}

} // namespace

Result<Format> parse_format(std::string_view text) {
    if (text == "cyclonedx") {
        return Format::CycloneDx;
    }
    if (text == "spdx") {
        return Format::Spdx;
    }
    return fail("unknown `--format {}` (expected `cyclonedx` or `spdx`)", text);
}

std::string purl(const ResolvedPackage& package, const LockedPackage* locked) {
    const auto& dep = package.declaration;
    const auto version = package.version ? std::optional{package.version->to_string()} : std::nullopt;
    switch (dep.kind) {
    case Dependency::Kind::Registry: {
        std::map<std::string, std::string> qualifiers;
        if (locked != nullptr && locked->checksum) {
            qualifiers.emplace("checksum", *locked->checksum);
        }
        if (locked != nullptr && locked->source.starts_with("registry+")) {
            qualifiers.emplace("repository_url", locked->source.substr(9));
        }
        return make_purl("generic", package.name, version, std::move(qualifiers));
    }
    case Dependency::Kind::Git: {
        if (const auto path = github_path(dep.git.url); path && package.commit) {
            return make_purl("github", *path, package.commit);
        }
        std::map<std::string, std::string> qualifiers;
        qualifiers.emplace("vcs_url", package.commit ? std::format("git+{}@{}", dep.git.url, *package.commit)
                                                     : "git+" + dep.git.url);
        return make_purl("generic", package.name, version, std::move(qualifiers));
    }
    case Dependency::Kind::Path: return make_purl("generic", package.name, version);
    case Dependency::Kind::System:
        return make_purl("generic", dep.system.package.empty() ? package.name : dep.system.package, std::nullopt);
    case Dependency::Kind::Vcpkg:
        return make_purl("generic", dep.vcpkg.port.empty() ? package.name : dep.vcpkg.port, std::nullopt);
    case Dependency::Kind::Conan: {
        // Roadmap 70: the purl spec's conan type, with user and channel as qualifiers.
        const auto& ref = dep.conan.reference;
        const bool exact = !ref.version.starts_with('[');
        std::map<std::string, std::string> qualifiers;
        if (ref.user) {
            qualifiers.emplace("user", *ref.user);
        }
        if (ref.channel) {
            qualifiers.emplace("channel", *ref.channel);
        }
        return make_purl("conan", ref.name, exact ? std::optional{ref.version} : std::nullopt, std::move(qualifiers));
    }
    case Dependency::Kind::Xmake: return make_purl("generic", dep.xmake.name, std::nullopt);
    }
    return make_purl("generic", package.name, version);
}

std::vector<Component> components(const Resolution& res, bool include_dev) {
    const auto normal = closure(res, res.root_dependencies);
    const auto dev = closure(res, res.root_dev_dependencies);
    std::vector<Component> out;
    for (const auto& p : res.packages) {
        Scope scope = Scope::Normal;
        if (!normal.contains(p.name)) {
            scope = dev.contains(p.name) ? Scope::Dev : Scope::Build;
        }
        if (scope != Scope::Normal && !include_dev) {
            continue;
        }
        const auto* locked = res.lockfile.find(p.name);
        Component c;
        c.name = p.name;
        c.from_environment = p.is_external();
        if (!c.from_environment && p.version) {
            c.version = p.version->to_string();
        }
        c.license = p.license;
        c.purl = purl(p, locked);
        if (locked != nullptr && locked->checksum && locked->checksum->starts_with("sha256:")) {
            c.sha256 = locked->checksum->substr(7);
        }
        c.commit = p.commit;
        if (p.declaration.kind == Dependency::Kind::Git) {
            c.vcs_url = p.declaration.git.url;
        }
        c.source = locked != nullptr ? locked->source : "";
        c.origin = std::string{origin_of(p.declaration)};
        c.scope = scope;
        c.dependencies = p.dependencies;
        if (include_dev) {
            c.dependencies.insert(c.dependencies.end(), p.build_dependencies.begin(), p.build_dependencies.end());
        }
        std::ranges::sort(c.dependencies);
        c.dependencies.erase(std::unique(c.dependencies.begin(), c.dependencies.end()), c.dependencies.end());
        out.push_back(std::move(c));
    }
    std::ranges::sort(out, {}, &Component::name);
    return out;
}

std::vector<std::string> license_warnings(const std::vector<Component>& list) {
    std::vector<std::string> out;
    for (const auto& c : list) {
        if (c.license || c.from_environment) {
            continue;
        }
        if (c.origin == "registry") {
            out.push_back(std::format("`{}` has no license in its index entry, so the SBOM says NOASSERTION; add "
                                      "`license = \"<SPDX expression>\"` to the dependency in cx.toml, or to its "
                                      "index entry",
                                      c.name));
        } else {
            out.push_back(std::format("`{}` has no license, so the SBOM says NOASSERTION; add `license = \"<SPDX "
                                      "expression>\"` to the dependency in cx.toml{}",
                                      c.name,
                                      c.origin == "path" || c.origin == "git" ? " (or to its own cx.toml)" : ""));
        }
    }
    return out;
}

Result<std::string> generate(const Resolution& res, const Options& options) {
    if (options.format == Format::Spdx && !options.vulnerabilities.empty()) {
        return fail("SPDX documents can't hold vulnerabilities; use `--format cyclonedx` with "
                    "`--with-vulnerabilities`");
    }
    const auto list = components(res, options.include_dev);
    const auto doc = options.format == Format::CycloneDx ? cyclonedx(res, options, list) : spdx(res, options, list);
    return doc.pretty() + "\n";
}

} // namespace cx::sbom

/**
 * @file pkg_config.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Translating requirements for pkg-config, and writing `.pc` files.
 */
#include "cx/buildsys/pkg_config.hpp"

#include "cx/project/manifest.hpp"
#include "cx/resolve/version_set.hpp"

#include <cctype>
#include <format>

namespace cx::pkg_config {
namespace {

std::string upper_identifier(std::string_view name) {
    std::string out;
    for (char c : to_identifier(std::string{name})) {
        out += static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    }
    return out;
}

std::string join(const std::vector<std::string>& items, std::string_view separator) {
    std::string out;
    for (const auto& item : items) {
        out += (out.empty() ? "" : std::string{separator}) + item;
    }
    return out;
}

} // namespace

Result<Check> check(std::string_view dependency, std::string_view module,
                    const std::optional<std::string>& requirement) {
    Check out{.dependency = std::string{dependency},
              .module = std::string{module},
              .spec = std::string{module},
              .below = std::nullopt,
              .requirement = requirement.value_or("")};
    if (!requirement) {
        return out;
    }
    auto set = VersionSet::parse_requirement(*requirement);
    if (!set) {
        return std::unexpected(std::move(set).error().with_context(std::format("dependency `{}`", dependency)));
    }
    if (const auto exact = set->as_exact()) {
        out.spec = std::format("{}={}", module, exact->release());
        return out;
    }
    const auto ranges = set->ranges();
    if (ranges.size() != 1) {
        return fail("dependency `{}`: pkg-config can only check one range of versions, not `{}`", dependency,
                    *requirement);
    }
    if (ranges.front().lower) {
        out.spec = std::format("{}>={}", module, *ranges.front().lower);
    }
    if (ranges.front().upper) {
        out.below = ranges.front().upper->to_string();
    }
    return out;
}

std::string prefix(std::string_view dependency) { return "CX_PC_" + upper_identifier(dependency); }

std::string find_module(const Check& check, std::string_view indent) {
    const auto var = prefix(check.dependency);
    std::string out;
    out += std::format("{}pkg_check_modules({} REQUIRED IMPORTED_TARGET \"{}\")\n", indent, var, check.spec);
    if (check.below) {
        // pkg-config got the lower bound; the upper one is checked here.
        out += std::format("{}if(NOT {}_VERSION VERSION_LESS \"{}\")\n", indent, var, *check.below);
        out += std::format("{}  message(FATAL_ERROR \"cx: dependency '{}' needs the pkg-config module '{}' {}, but "
                           "found version ${{{}_VERSION}}.\")\n",
                           indent, check.dependency, check.module, check.requirement, var);
        out += std::format("{}endif()\n", indent);
    }
    return out;
}

std::string requires_entry(const Check& check) {
    // "gtk4>=4.10.0" -> "gtk4 >= 4.10.0"; "zlib=1.3.1" -> "zlib = 1.3.1".
    const auto op = check.spec.find_first_of("<>=", check.module.size());
    if (op == std::string::npos) {
        return check.module;
    }
    const auto version = check.spec.find_first_not_of("<>=", op);
    return std::format("{} {} {}", check.module, check.spec.substr(op, version - op), check.spec.substr(version));
}

std::string pc_template(const PcFile& pc) {
    std::string out;
    out += "prefix=${pcfiledir}/@CX_PC_PREFIX@\n";
    out += "exec_prefix=${prefix}\n";
    out += "libdir=${prefix}/@CMAKE_INSTALL_LIBDIR@\n";
    out += "includedir=${prefix}/@CMAKE_INSTALL_INCLUDEDIR@\n\n";
    out += std::format("Name: {}\n", pc.name);
    out += std::format("Description: {}\n", pc.description);
    out += std::format("Version: {}\n", pc.version);
    if (!pc.requires_public.empty()) {
        out += std::format("Requires: {}\n", join(pc.requires_public, ", "));
    }
    if (!pc.requires_private.empty()) {
        out += std::format("Requires.private: {}\n", join(pc.requires_private, ", "));
    }
    std::string libs = "-L${libdir}";
    for (const auto& lib : pc.libs) {
        libs += " -l" + lib;
    }
    out += std::format("Libs: {}\n", libs);
    if (!pc.libs_private.empty()) {
        std::string priv;
        for (const auto& lib : pc.libs_private) {
            priv += (priv.empty() ? "-l" : " -l") + lib;
        }
        out += std::format("Libs.private: {}\n", priv);
    }
    std::string cflags = "-I${includedir}";
    for (const auto& define : pc.defines) {
        cflags += " -D" + define;
    }
    out += std::format("Cflags: {}\n", cflags);
    return out;
}

} // namespace cx::pkg_config

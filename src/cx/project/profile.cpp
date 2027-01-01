/**
 * @file profile.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Resolving profiles through their `inherits` chains.
 */
#include "cx/project/profile.hpp"

#include <algorithm>
#include <array>
#include <optional>
#include <string>
#include <vector>

namespace cx {
namespace {

constexpr std::array kSanitizers{"address", "undefined", "thread", "memory", "leak"};

/// The settings of the built-in profiles that build on `debug`. A `[profile.<name>]` of the
/// same name is applied over them.
std::optional<ProfileSpec> builtin_spec(std::string_view name) {
    if (name != "coverage" && name != "fuzz") {
        return std::nullopt;
    }
    ProfileSpec spec;
    spec.inherits = "debug";
    if (name == "fuzz") {
        // Fast enough to fuzz, still debuggable; libFuzzer finds memory errors through ASan.
        spec.opt_level = "1";
        spec.sanitizers = std::vector<std::string>{"address", "undefined"};
    }
    return spec;
}

void apply(Profile& profile, const ProfileSpec& s, std::string_view section) {
    if (s.standard) {
        profile.standard = *s.standard;
        profile.standard_section = std::string{section};
    }
    if (s.opt_level) {
        profile.opt_level = *s.opt_level;
    }
    if (s.debug) {
        profile.debug = *s.debug;
    }
    if (s.lto) {
        profile.lto = *s.lto;
    }
    if (s.sanitizers) {
        profile.sanitizers = *s.sanitizers;
    }
    if (s.unity) {
        profile.unity = *s.unity;
    }
    if (s.unity_batch_size) {
        profile.unity_batch_size = *s.unity_batch_size;
    }
    if (s.reproducible) {
        profile.reproducible = *s.reproducible;
    }
    profile.defines.insert(profile.defines.end(), s.defines.begin(), s.defines.end());
    profile.flags.insert(profile.flags.end(), s.flags.begin(), s.flags.end());
    profile.c_flags.insert(profile.c_flags.end(), s.c_flags.begin(), s.c_flags.end());
    profile.cxx_flags.insert(profile.cxx_flags.end(), s.cxx_flags.begin(), s.cxx_flags.end());
    profile.link_flags.insert(profile.link_flags.end(), s.link_flags.begin(), s.link_flags.end());
}

/// What CMake's build type already gives: Debug is -O0 -g, Release is -O3 without -g.
std::string_view base_opt_level(bool optimized) { return optimized ? "3" : "0"; }

} // namespace

bool Profile::overrides_opt_level() const { return opt_level != base_opt_level(optimized_base); }

bool Profile::overrides_debug() const { return debug != !optimized_base; }

std::string Profile::describe() const {
    std::string out = opt_level == "0" ? "unoptimized" : "optimized";
    if (debug) {
        out += " + debuginfo";
    }
    if (lto) {
        out += " + lto";
    }
    for (const auto& s : sanitizers) {
        out += " + " + s;
    }
    if (coverage) {
        out += " + coverage";
    }
    if (fuzz) {
        out += " + fuzzer";
    }
    if (unity) {
        out += " + unity";
    }
    if (reproducible) {
        out += " + reproducible";
    }

    return out;
}

Result<void> check_profile_standard(const Manifest& member, const Profile& profile) {
    if (!profile.standard) {
        return {};
    }
    const auto lang = member.language == Language::Cxx ? "C++" : "C";
    if (!is_known_standard(member.language, *profile.standard)) {
        return fail("`profile.{}.standard = {}` is not a {} standard, and `{}` is written in {}", profile.standard_section,
                    *profile.standard, lang, member.name, lang);
    }
    if (standard_year(member.language, *profile.standard) < standard_year(member.language, member.standard)) {
        return fail("`profile.{0}.standard = {1}` is older than `package.standard = {2}` of `{3}`; a profile may only "
                    "raise the standard: set `standard` to {2} or newer, or lower `package.standard`",
                    profile.standard_section, *profile.standard, member.standard, member.name);
    }
    return {};
}

Result<void> apply_profile_standard(Manifest& member, const Profile& profile) {
    return check_profile_standard(member, profile).transform([&] {
        if (profile.standard) {
            member.standard = *profile.standard;
            member.standard_profile = profile.standard_section;
        }
    });
}

bool is_known_sanitizer(std::string_view name) { return std::ranges::contains(kSanitizers, name); }

bool is_builtin_profile(std::string_view name) {
    return name == "debug" || name == "release" || builtin_spec(name).has_value();
}

bool is_valid_profile_name(std::string_view name) { return is_valid_name(name) && name != "cx" && name != "package"; }

Result<Profile> resolve_profile(const Manifest& manifest, std::string_view name) {
    // The chain from `name` up to a built-in profile, most derived first.
    std::vector<std::string> chain;
    for (std::string current{name};;) {
        if (std::ranges::contains(chain, current)) {
            std::string cycle;
            for (const auto& c : chain) {
                cycle += c + " -> ";
            }
            return fail("profile `{}` inherits from itself: {}{}; let one of them inherit \"debug\" or \"release\"",
                        name, cycle, current);
        }
        chain.push_back(current);
        if (current == "debug" || current == "release") {
            break;
        }
        auto it = manifest.profiles.find(current);
        const auto builtin = builtin_spec(current);
        if (it == manifest.profiles.end() && builtin) {
            current = *builtin->inherits;
            continue;
        }
        if (it == manifest.profiles.end()) {
            if (current == name) {
                std::string known = "debug, release, coverage, fuzz";
                for (const auto& [n, _] : manifest.profiles) {
                    if (!is_builtin_profile(n)) {
                        known += ", " + n;
                    }
                }
                return fail("profile `{}` is not defined (available: {}); add a `[profile.{}]` section with "
                            "`inherits = \"debug\"` or `\"release\"` to cx.toml",
                            name, known, name);
            }
            return fail("profile `{}` inherits from `{}`, which is not defined", chain[chain.size() - 2], current);
        }
        if (!it->second.inherits && !builtin) {
            return fail("profile `{0}` must say which profile it builds on: add `inherits = \"debug\"` or "
                        "`inherits = \"release\"` to `[profile.{0}]`",
                        current);
        }
        current = it->second.inherits ? *it->second.inherits : *builtin->inherits;
    }

    Profile profile;
    profile.name = std::string{name};
    profile.optimized_base = chain.back() == "release";
    profile.opt_level = std::string{base_opt_level(profile.optimized_base)};
    profile.debug = !profile.optimized_base;
    profile.unity = manifest.build.unity;
    profile.coverage = std::ranges::contains(chain, "coverage");
    profile.fuzz = std::ranges::contains(chain, "fuzz");
    // Apply from the built-in profile down to `name`: a built-in's own settings first,
    // then its [profile.<name>] section.
    for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
        if (const auto builtin = builtin_spec(*it)) {
            apply(profile, *builtin, *it);
        }
        if (auto spec = manifest.profiles.find(*it); spec != manifest.profiles.end()) {
            apply(profile, spec->second, *it);
        }
    }
    return profile;
}

} // namespace cx

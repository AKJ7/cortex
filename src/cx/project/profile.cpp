#include "cx/project/profile.hpp"

#include <algorithm>
#include <array>

namespace cx {
namespace {

constexpr std::array kSanitizers{"address", "undefined", "thread", "memory", "leak"};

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
    return out;
}

bool is_known_sanitizer(std::string_view name) { return std::ranges::contains(kSanitizers, name); }

bool is_valid_profile_name(std::string_view name) {
    return is_valid_package_name(name) && name != "cx" && name != "package";
}

Result<Profile> resolve_profile(const Manifest& manifest, std::string_view name) {
    // The chain from `name` up to a built-in profile, most derived first.
    std::vector<std::string> chain;
    for (std::string current{name};;) {
        if (std::ranges::contains(chain, current)) {
            std::string cycle;
            for (const auto& c : chain) {
                cycle += c + " -> ";
            }
            return fail("profile `{}` inherits from itself: {}{}", name, cycle, current);
        }
        chain.push_back(current);
        if (current == "debug" || current == "release") {
            break;
        }
        auto it = manifest.profiles.find(current);
        if (it == manifest.profiles.end()) {
            if (current == name) {
                std::string known = "debug, release";
                for (const auto& [n, _] : manifest.profiles) {
                    if (n != "debug" && n != "release") {
                        known += ", " + n;
                    }
                }
                return fail("profile `{}` is not defined (available: {}); add a `[profile.{}]` section with "
                            "`inherits = \"debug\"` or `\"release\"` to cx.toml",
                            name, known, name);
            }
            return fail("profile `{}` inherits from `{}`, which is not defined", chain[chain.size() - 2], current);
        }
        if (!it->second.inherits) {
            return fail("profile `{0}` must say which profile it builds on: add `inherits = \"debug\"` or "
                        "`inherits = \"release\"` to `[profile.{0}]`",
                        current);
        }
        current = *it->second.inherits;
    }

    Profile profile;
    profile.name = std::string{name};
    profile.optimized_base = chain.back() == "release";
    profile.opt_level = std::string{base_opt_level(profile.optimized_base)};
    profile.debug = !profile.optimized_base;
    // Apply from the built-in profile down to `name`.
    for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
        auto spec = manifest.profiles.find(*it);
        if (spec == manifest.profiles.end()) {
            continue;
        }
        const auto& s = spec->second;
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
        profile.defines.insert(profile.defines.end(), s.defines.begin(), s.defines.end());
        profile.flags.insert(profile.flags.end(), s.flags.begin(), s.flags.end());
        profile.link_flags.insert(profile.link_flags.end(), s.link_flags.begin(), s.link_flags.end());
    }
    return profile;
}

} // namespace cx

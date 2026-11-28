#pragma once

// Platform conditions for `[target.'cfg(...)'.dependencies]` (roadmap 18).
//
//   cfg(windows)                      cfg(unix)
//   cfg(target_os = "linux")          cfg(target_arch = "aarch64")
//   cfg(target_env = "musl")          cfg(target_vendor = "apple")
//   cfg(target_family = "unix")
//   cfg(all(unix, not(target_os = "macos")))     cfg(any(...))
//
// A `[target.<triple>]` key is a condition too: it holds when the platform is the
// one the triple describes.

#include "cx/support/error.hpp"

#include <string>
#include <string_view>
#include <vector>

namespace cx::cfg {

/// What conditions are evaluated against. Values use Rust's `cfg` spellings
/// ("x86_64", "aarch64", "linux", "macos", "windows", "gnu", "msvc", ...).
struct Platform {
    std::string arch;
    std::string vendor; // "unknown" when the triple doesn't say
    std::string os;
    std::string env;    // "" when there is none
    std::string family; // "unix", "windows" or ""

    bool operator==(const Platform &) const = default;
};

/// The platform cx itself was built for: what a build without `--target` targets.
Platform host();

/// The platform a target triple names: "aarch64-unknown-linux-gnu", "x86_64-pc-windows-msvc",
/// "arm64-apple-darwin", "x86_64-w64-mingw32", "arm-linux-gnueabihf", ...
Platform from_triple(std::string_view triple);

/// A parsed `cfg(...)` expression.
struct Expr {
    enum class Kind { All, Any, Not, Flag, Equals } kind = Kind::All;
    std::string key;   // Flag: "unix" / "windows"; Equals: "target_os", ...
    std::string value; // Equals
    std::vector<Expr> children;
};

/// Parses `cfg(...)`, the whole key as written in cx.toml.
Result<Expr> parse(std::string_view text);

[[nodiscard]] bool evaluate(const Expr &expr, const Platform &platform);

/// Whether `key` is a `cfg(...)` expression (else it is a target triple).
[[nodiscard]] bool is_cfg(std::string_view key);

/// Checks a `[target.<key>]` key: a valid `cfg(...)` or a valid triple.
Result<void> check_key(std::string_view key);

/// Whether `[target.<key>]` applies to `platform`: the condition holds, or the triple
/// describes the same platform. Keys are checked when the manifest is parsed, so a
/// key that doesn't parse here simply doesn't apply.
[[nodiscard]] bool applies(std::string_view key, const Platform &platform);

} // namespace cx::cfg

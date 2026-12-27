#include "cx/project/cfg.hpp"

#include "cx/formats/limits.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdlib> // for __GLIBC__, which libc headers define
#include <format>
#include <ranges>

namespace cx::cfg {
namespace {

constexpr std::array<std::string_view, 5> kKeys{"target_os", "target_arch", "target_env", "target_vendor",
                                                "target_family"};

bool is_ident_char(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

std::vector<std::string> split_triple(std::string_view triple) {
    std::vector<std::string> parts;
    for (auto part : triple | std::views::split('-')) {
        parts.emplace_back(part.begin(), part.end());
    }
    return parts;
}

std::string normalize_arch(std::string_view arch) {
    if (arch == "arm64" || arch.starts_with("aarch64")) {
        return "aarch64";
    }
    if (arch == "amd64" || arch == "x86_64" || arch == "x64") {
        return "x86_64";
    }
    if (arch.size() == 4 && arch[0] == 'i' && arch.substr(2) == "86") {
        return "x86"; // i386, i586, i686
    }
    if (arch.starts_with("riscv64")) {
        return "riscv64";
    }
    if (arch.starts_with("riscv32")) {
        return "riscv32";
    }
    if (arch.starts_with("arm") || arch.starts_with("thumb")) {
        return "arm";
    }
    return std::string{arch};
}

/// The `target_os` value a triple component stands for, or "" if it isn't one.
std::string os_of(std::string_view part) {
    if (part.starts_with("linux")) {
        return "linux";
    }
    if (part == "windows" || part.starts_with("mingw") || part == "cygwin") {
        return "windows";
    }
    if (part.starts_with("darwin") || part.starts_with("macos")) {
        return "macos";
    }
    for (std::string_view os : {"android", "ios", "freebsd", "netbsd", "openbsd", "dragonfly", "solaris", "illumos",
                                "haiku", "emscripten", "wasi", "none"}) {
        if (part.starts_with(os)) {
            return std::string{os};
        }
    }
    return {};
}

std::string env_of(std::string_view part) {
    for (std::string_view env : {"gnu", "musl", "msvc", "uclibc"}) {
        if (part.starts_with(env)) {
            return std::string{env};
        }
    }
    return {};
}

std::string family_of(std::string_view os) {
    if (os == "windows") {
        return "windows";
    }
    for (std::string_view unix_os : {"linux", "macos", "ios", "android", "freebsd", "netbsd", "openbsd", "dragonfly",
                                     "solaris", "illumos", "haiku", "emscripten"}) {
        if (os == unix_os) {
            return "unix";
        }
    }
    return {};
}

class Parser {
  public:
    explicit Parser(std::string_view text) : text_(text) {}

    Result<Expr> parse_all() {
        auto expr = parse_expr();
        if (!expr) {
            return expr;
        }
        skip_space();
        if (pos_ != text_.size()) {
            return std::unexpected(error("unexpected `" + std::string{text_.substr(pos_)} + "`"));
        }
        return expr;
    }

  private:
    std::string_view text_;
    std::size_t pos_ = 0;
    std::size_t depth_ = 0; // of `all(...)`, `any(...)` and `not(...)`, each of which recurses

    void skip_space() {
        while (pos_ < text_.size() && (text_[pos_] == ' ' || text_[pos_] == '\t')) {
            ++pos_;
        }
    }

    bool consume(char c) {
        skip_space();
        if (pos_ < text_.size() && text_[pos_] == c) {
            ++pos_;
            return true;
        }
        return false;
    }

    [[nodiscard]] Error error(std::string_view what) const {
        return Error{std::format("invalid condition `{}`: {} (at column {})", text_, what, pos_ + 1)};
    }

    std::string ident() {
        skip_space();
        const auto start = pos_;
        while (pos_ < text_.size() && is_ident_char(text_[pos_])) {
            ++pos_;
        }
        return std::string{text_.substr(start, pos_ - start)};
    }

    Result<std::vector<Expr>> parse_list() {
        std::vector<Expr> out;
        if (!consume('(')) {
            return std::unexpected(error("expected `(`"));
        }
        if (consume(')')) {
            return out;
        }
        while (true) {
            auto expr = parse_expr();
            if (!expr) {
                return std::unexpected(expr.error());
            }
            out.push_back(std::move(*expr));
            if (consume(')')) {
                return out;
            }
            if (!consume(',')) {
                return std::unexpected(error("expected `,` or `)`"));
            }
            if (consume(')')) {
                return out; // a trailing comma
            }
        }
    }

    Result<Expr> parse_expr() {
        const auto name = ident();
        if (name.empty()) {
            return std::unexpected(error("expected a name like `unix`, `windows`, `target_os = \"...\"`, `all(...)`, "
                                         "`any(...)` or `not(...)`"));
        }
        if (name == "all" || name == "any" || name == "not") {
            if (depth_ >= archive::kMaxNesting) {
                return std::unexpected(
                    error(std::format("conditions are nested more than {} levels deep", archive::kMaxNesting)));
            }
            ++depth_;
            auto children = parse_list();
            --depth_;
            if (!children) {
                return std::unexpected(children.error());
            }
            if (name == "not" && children->size() != 1) {
                return std::unexpected(error("`not(...)` takes exactly one condition"));
            }
            return Expr{.kind = name == "all" ? Expr::Kind::All : (name == "any" ? Expr::Kind::Any : Expr::Kind::Not),
                        .key = {},
                        .value = {},
                        .children = std::move(*children)};
        }
        if (consume('=')) {
            if (!std::ranges::contains(kKeys, name)) {
                return std::unexpected(error(std::format(
                    "unknown key `{}` (expected target_os, target_arch, target_env, target_vendor or target_family)",
                    name)));
            }
            skip_space();
            if (!consume('"')) {
                return std::unexpected(
                    error(std::format("`{}` needs a quoted value, e.g. {} = \"linux\"", name, name)));
            }
            const auto start = pos_;
            while (pos_ < text_.size() && text_[pos_] != '"') {
                ++pos_;
            }
            if (pos_ == text_.size()) {
                return std::unexpected(error("unterminated string"));
            }
            auto value = std::string{text_.substr(start, pos_ - start)};
            ++pos_;
            return Expr{.kind = Expr::Kind::Equals, .key = name, .value = std::move(value), .children = {}};
        }
        if (name != "unix" && name != "windows") {
            return std::unexpected(error(std::format("unknown condition `{}` (expected `unix`, `windows`, "
                                                     "`<key> = \"<value>\"`, `all`, `any` or `not`)",
                                                     name)));
        }
        return Expr{.kind = Expr::Kind::Flag, .key = name, .value = {}, .children = {}};
    }
};

bool valid_triple(std::string_view triple) {
    return !triple.empty() && std::ranges::all_of(triple, [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' ||
               c == '.';
    });
}

} // namespace

Platform host() {
    Platform p;
#if defined(__x86_64__) || defined(_M_X64)
    p.arch = "x86_64";
#elif defined(__aarch64__) || defined(_M_ARM64)
    p.arch = "aarch64";
#elif defined(__i386__) || defined(_M_IX86)
    p.arch = "x86";
#elif defined(__arm__) || defined(_M_ARM)
    p.arch = "arm";
#elif defined(__riscv) && __riscv_xlen == 64
    p.arch = "riscv64";
#else
    p.arch = "unknown";
#endif
#if defined(_WIN32)
    p.os = "windows";
    p.vendor = "pc";
#if defined(_MSC_VER)
    p.env = "msvc";
#else
    p.env = "gnu";
#endif
#elif defined(__APPLE__)
    p.os = "macos";
    p.vendor = "apple";
#elif defined(__ANDROID__)
    p.os = "android";
    p.vendor = "unknown";
#elif defined(__linux__)
    p.os = "linux";
    p.vendor = "unknown";
#if defined(__GLIBC__)
    p.env = "gnu";
#else
    p.env = "musl";
#endif
#elif defined(__FreeBSD__)
    p.os = "freebsd";
    p.vendor = "unknown";
#elif defined(__NetBSD__)
    p.os = "netbsd";
    p.vendor = "unknown";
#elif defined(__OpenBSD__)
    p.os = "openbsd";
    p.vendor = "unknown";
#else
    p.os = "unknown";
    p.vendor = "unknown";
#endif
    p.family = family_of(p.os);
    return p;
}

Platform from_triple(std::string_view triple) {
    const auto parts = split_triple(triple);
    Platform p;
    p.arch = normalize_arch(parts.front());
    p.vendor = "unknown";
    std::size_t os_index = parts.size();
    for (std::size_t i = 1; i < parts.size(); ++i) {
        if (auto os = os_of(parts[i]); !os.empty()) {
            p.os = std::move(os);
            os_index = i;
            break;
        }
    }
    if (os_index == parts.size()) {
        p.os = parts.size() > 2 ? parts[2] : "unknown"; // e.g. wasm32-unknown-unknown
    }
    // The vendor sits between the architecture and the OS, when there is one.
    if (os_index >= 2 && os_index < parts.size()) {
        p.vendor = parts[1] == "w64" ? "pc" : parts[1];
    } else if (p.os == "macos" || p.os == "ios") {
        p.vendor = "apple";
    }
    if (os_index + 1 < parts.size()) {
        if (p.os == "linux" && parts[os_index + 1].starts_with("android")) {
            p.os = "android"; // aarch64-linux-android21
        } else {
            p.env = env_of(parts[os_index + 1]);
        }
    }
    if (os_index < parts.size() && parts[os_index].starts_with("mingw")) {
        p.env = "gnu";
    }
    p.family = family_of(p.os);
    return p;
}

Result<Expr> parse(std::string_view text) {
    if (!is_cfg(text)) {
        return fail("invalid condition `{}`: write it as `cfg(...)`", text);
    }
    Parser parser{text.substr(4, text.size() - 5)};
    return parser.parse_all().transform_error(
        [&](const Error &e) { return Error{std::format("{} in `{}`", e.message(), text)}; });
}

bool evaluate(const Expr &expr, const Platform &platform) {
    switch (expr.kind) {
    case Expr::Kind::All:
        return std::ranges::all_of(expr.children, [&](const Expr &e) { return evaluate(e, platform); });
    case Expr::Kind::Any:
        return std::ranges::any_of(expr.children, [&](const Expr &e) { return evaluate(e, platform); });
    case Expr::Kind::Not:
        return !evaluate(expr.children.front(), platform);
    case Expr::Kind::Flag:
        return platform.family == expr.key;
    case Expr::Kind::Equals:
        if (expr.key == "target_os") {
            return platform.os == expr.value;
        }
        if (expr.key == "target_arch") {
            return platform.arch == expr.value;
        }
        if (expr.key == "target_env") {
            return platform.env == expr.value;
        }
        if (expr.key == "target_vendor") {
            return platform.vendor == expr.value;
        }
        return platform.family == expr.value;
    }
    return false;
}

bool is_cfg(std::string_view key) {
    return key.starts_with("cfg(") && key.ends_with(')');
}

Result<void> check_key(std::string_view key) {
    if (is_cfg(key)) {
        return parse(key).transform([](const Expr &) {});
    }
    if (key.starts_with("cfg")) {
        return fail("invalid condition `{}`: write it as `cfg(...)`, e.g. `[target.'cfg(windows)'.dependencies]`", key);
    }
    if (!valid_triple(key)) {
        return fail("invalid target `{}`: use a triple (letters, digits, `-`, `_` and `.`, e.g. `aarch64-linux-gnu`) "
                    "or a condition like `cfg(unix)`",
                    key);
    }
    return {};
}

bool applies(std::string_view key, const Platform &platform) {
    if (is_cfg(key)) {
        auto expr = parse(key);
        return expr && evaluate(*expr, platform);
    }
    const auto described = from_triple(key);
    // The vendor is often left out of triples ("x86_64-linux-gnu"), so only compare it when both name one.
    return described.arch == platform.arch && described.os == platform.os && described.env == platform.env &&
           (described.vendor == "unknown" || platform.vendor == "unknown" || described.vendor == platform.vendor);
}

} // namespace cx::cfg

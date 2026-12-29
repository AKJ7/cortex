/**
 * @file importer.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Reading CMakeLists.txt and vcpkg.json, and drafting a cx.toml from them.
 */
#include "cx/project/importer.hpp"

#include "cx/formats/json.hpp"
#include "cx/formats/toml.hpp"
#include "cx/resolve/semver.hpp"
#include "cx/support/fs.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <format>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cx::importer {

namespace {

using std::filesystem::path;

std::string lower(std::string_view text) {
    std::string out{text};
    for (char& c : out) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

std::string upper(std::string_view text) {
    std::string out{text};
    for (char& c : out) {
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    }
    return out;
}

/// `fmt`, `nlohmann-json` and `nlohmann_json` compare equal.
std::string normalized(std::string_view name) {
    std::string out = lower(name);
    std::ranges::replace(out, '-', '_');
    return out;
}

void add_unique(std::vector<std::string>& list, std::string item) {
    if (!std::ranges::contains(list, item)) {
        list.push_back(std::move(item));
    }
}

/// A name cx accepts for a package or dependency: letters, digits, `-` and `_`, starting
/// with a letter. Nothing when there's no letter to start with.
std::optional<std::string> package_name(std::string_view text) {
    std::string out;
    for (char c : text) {
        const auto u = static_cast<unsigned char>(c);
        if (std::isalnum(u) != 0 || c == '-' || c == '_') {
            out += c;
        } else if (!out.empty() && out.back() != '-') {
            out += '-';
        }
    }
    while (!out.empty() && std::isalpha(static_cast<unsigned char>(out.front())) == 0) {
        out.erase(0, 1);
    }
    while (!out.empty() && out.back() == '-') {
        out.pop_back();
    }
    if (out.empty() || !is_valid_package_name(out)) {
        return std::nullopt;
    }
    return out;
}

/// "1.2" -> "1.2.0"; nothing when the text isn't a version cx can use.
std::optional<std::string> semver_of(std::string_view text) {
    if (text.starts_with('v')) {
        text.remove_prefix(1);
    }
    if (const auto hash = text.find('#'); hash != std::string_view::npos) {
        text = text.substr(0, hash); // vcpkg's port version
    }
    std::string candidate{text};
    if (Version::parse(candidate)) {
        return candidate;
    }
    std::vector<std::string> parts;
    std::size_t start = 0;
    while (start <= candidate.size()) {
        const auto dot = candidate.find('.', start);
        parts.push_back(candidate.substr(start, dot == std::string::npos ? std::string::npos : dot - start));
        if (dot == std::string::npos) {
            break;
        }
        start = dot + 1;
    }
    if (parts.empty() || parts.size() > 4) {
        return std::nullopt;
    }
    parts.resize(3, "0");
    candidate = std::format("{}.{}.{}", parts[0], parts[1], parts[2]);
    if (Version::parse(candidate)) {
        return candidate;
    }
    return std::nullopt;
}

bool is_header(const path& p) {
    const auto ext = lower(p.extension().string());
    return ext == ".h" || ext == ".hh" || ext == ".hpp" || ext == ".hxx" || ext == ".h++" || ext == ".inl" ||
           ext == ".ipp" || ext == ".tpp";
}

/// Where vcpkg ports (and the libraries behind find_package) are usually found: the
/// find_package name and the targets to link. Only well-known, stable names.
struct KnownLibrary {
    std::string_view port;
    std::string_view package;
    std::string_view targets; ///< Space-separated.
    bool test = false;        ///< A test framework: a dev-dependency.
};

constexpr std::array kKnown{
    KnownLibrary{"asio", "asio", "asio::asio"},
    KnownLibrary{"benchmark", "benchmark", "benchmark::benchmark", true},
    KnownLibrary{"catch2", "Catch2", "Catch2::Catch2WithMain", true},
    KnownLibrary{"cli11", "CLI11", "CLI11::CLI11"},
    KnownLibrary{"curl", "CURL", "CURL::libcurl"},
    KnownLibrary{"cxxopts", "cxxopts", "cxxopts::cxxopts"},
    KnownLibrary{"doctest", "doctest", "doctest::doctest", true},
    KnownLibrary{"eigen3", "Eigen3", "Eigen3::Eigen"},
    KnownLibrary{"fmt", "fmt", "fmt::fmt"},
    KnownLibrary{"glm", "glm", "glm::glm"},
    KnownLibrary{"gtest", "GTest", "GTest::gtest_main", true},
    KnownLibrary{"libpng", "PNG", "PNG::PNG"},
    KnownLibrary{"magic-enum", "magic_enum", "magic_enum::magic_enum"},
    KnownLibrary{"nlohmann-json", "nlohmann_json", "nlohmann_json::nlohmann_json"},
    KnownLibrary{"openssl", "OpenSSL", "OpenSSL::SSL OpenSSL::Crypto"},
    KnownLibrary{"protobuf", "protobuf", "protobuf::libprotobuf"},
    KnownLibrary{"range-v3", "range-v3", "range-v3::range-v3"},
    KnownLibrary{"sdl2", "SDL2", "SDL2::SDL2"},
    KnownLibrary{"spdlog", "spdlog", "spdlog::spdlog"},
    KnownLibrary{"sqlite3", "unofficial-sqlite3", "unofficial::sqlite3::sqlite3"},
    KnownLibrary{"tl-expected", "tl-expected", "tl::expected"},
    KnownLibrary{"tomlplusplus", "tomlplusplus", "tomlplusplus::tomlplusplus"},
    KnownLibrary{"yaml-cpp", "yaml-cpp", "yaml-cpp::yaml-cpp"},
    KnownLibrary{"zlib", "ZLIB", "ZLIB::ZLIB"},
};

const KnownLibrary* known_port(std::string_view port) {
    const auto it = std::ranges::find(kKnown, port, &KnownLibrary::port);
    return it == kKnown.end() ? nullptr : &*it;
}

const KnownLibrary* known_package(std::string_view package) {
    const auto key = normalized(package);
    const auto it = std::ranges::find_if(
        kKnown, [&](const KnownLibrary& k) { return normalized(k.package) == key || normalized(k.port) == key; });
    return it == kKnown.end() ? nullptr : &*it;
}

std::vector<std::string> split_spaces(std::string_view text) {
    std::vector<std::string> out;
    std::size_t start = 0;
    while (start < text.size()) {
        const auto end = text.find(' ', start);
        out.emplace_back(text.substr(start, end == std::string_view::npos ? std::string_view::npos : end - start));
        if (end == std::string_view::npos) {
            break;
        }
        start = end + 1;
    }
    return out;
}

// --- platform conditions ----------------------------------------------------------

std::string cfg_all(const std::vector<std::string>& terms) {
    if (terms.size() == 1) {
        return terms.front();
    }
    std::string out = "all(";
    for (std::size_t i = 0; i < terms.size(); ++i) {
        out += (i == 0 ? "" : ", ") + terms[i];
    }
    return out + ")";
}

std::string cfg_any(const std::vector<std::string>& terms) {
    if (terms.size() == 1) {
        return terms.front();
    }
    std::string out = "any(";
    for (std::size_t i = 0; i < terms.size(); ++i) {
        out += (i == 0 ? "" : ", ") + terms[i];
    }
    return out + ")";
}

/// The inside of `cfg(...)` for a vcpkg platform identifier.
std::optional<std::string> vcpkg_term(std::string_view id) {
    if (id == "windows") {
        return "windows";
    }
    for (auto [vcpkg, os] : std::array<std::pair<std::string_view, std::string_view>, 6>{{{"linux", "linux"},
                                                                                          {"osx", "macos"},
                                                                                          {"android", "android"},
                                                                                          {"ios", "ios"},
                                                                                          {"freebsd", "freebsd"},
                                                                                          {"openbsd", "openbsd"}}}) {
        if (id == vcpkg) {
            return std::format("target_os = \"{}\"", os);
        }
    }
    if (id == "x64") {
        return "target_arch = \"x86_64\"";
    }
    if (id == "arm64") {
        return "target_arch = \"aarch64\"";
    }
    return std::nullopt;
}

/// A recursive-descent reader of vcpkg's platform expressions: `!`, `&`, `|` (and `,`,
/// its older spelling of `|`), and parentheses.
class PlatformParser {
public:
    explicit PlatformParser(std::string_view text) : text_(text) {}

    std::optional<std::string> parse() {
        auto out = any();
        space();
        if (!out || pos_ != text_.size()) {
            return std::nullopt;
        }
        return out;
    }

private:
    std::string_view text_;
    std::size_t pos_ = 0;

    void space() {
        while (pos_ < text_.size() && text_[pos_] == ' ') {
            ++pos_;
        }
    }
    bool consume(char c) {
        space();
        if (pos_ < text_.size() && text_[pos_] == c) {
            ++pos_;
            return true;
        }
        return false;
    }
    std::optional<std::string> any() {
        std::vector<std::string> terms;
        do {
            auto term = all();
            if (!term) {
                return std::nullopt;
            }
            terms.push_back(std::move(*term));
        } while (consume('|') || consume(','));
        return cfg_any(terms);
    }
    std::optional<std::string> all() {
        std::vector<std::string> terms;
        do {
            auto term = unary();
            if (!term) {
                return std::nullopt;
            }
            terms.push_back(std::move(*term));
        } while (consume('&'));
        return cfg_all(terms);
    }
    std::optional<std::string> unary() {
        if (consume('!')) {
            auto inner = unary();
            return inner ? std::optional{std::format("not({})", *inner)} : std::nullopt;
        }
        if (consume('(')) {
            auto inner = any();
            return inner && consume(')') ? inner : std::nullopt;
        }
        space();
        const auto start = pos_;
        while (pos_ < text_.size() && (std::isalnum(static_cast<unsigned char>(text_[pos_])) != 0 ||
                                       text_[pos_] == '-' || text_[pos_] == '_')) {
            ++pos_;
        }
        return vcpkg_term(text_.substr(start, pos_ - start));
    }
};

// --- CMake ------------------------------------------------------------------------

/// The tokenizer: CMake's grammar (cmake-language(7)) without evaluating anything.
class Tokenizer {
public:
    explicit Tokenizer(std::string_view text) : text_(text) {}

    Result<std::vector<CMakeCommand>> commands() {
        std::vector<CMakeCommand> out;
        while (true) {
            if (auto skipped = skip_space_and_comments(); !skipped) {
                return std::unexpected(skipped.error());
            }
            if (pos_ >= text_.size()) {
                return out;
            }
            const auto line = line_;
            const auto start = pos_;
            while (pos_ < text_.size() &&
                   (std::isalnum(static_cast<unsigned char>(text_[pos_])) != 0 || text_[pos_] == '_')) {
                ++pos_;
            }
            if (pos_ == start) {
                return fail_from(pos_, "expected a command name", "line {}: expected a command name, found `{}`", line_,
                                 text_[pos_]);
            }
            CMakeCommand command{.name = lower(text_.substr(start, pos_ - start)), .arguments = {}, .line = line};
            while (pos_ < text_.size() && (text_[pos_] == ' ' || text_[pos_] == '\t')) {
                ++pos_;
            }
            if (pos_ >= text_.size() || text_[pos_] != '(') {
                return fail_from(start, "expected `(` after this", "line {}: expected `(` after `{}`", line_,
                                 command.name);
            }
            ++pos_;
            if (auto args = arguments(command.arguments); !args) {
                return std::unexpected(args.error());
            }
            out.push_back(std::move(command));
        }
    }

private:
    /// An error about the text from `start` to the current position, at least one character.
    template <typename... Args>
    [[nodiscard]] std::unexpected<Error> fail_from(std::size_t start, std::string label,
                                                   std::format_string<Args...> fmt, Args&&... args) const {
        return std::unexpected(Error{std::format(fmt, std::forward<Args>(args)...)}.at(
            {.offset = start, .length = pos_ > start ? pos_ - start : 1}, std::move(label)));
    }

    std::string_view text_;
    std::size_t pos_ = 0;
    int line_ = 1;

    void advance() {
        if (text_[pos_] == '\n') {
            ++line_;
        }
        ++pos_;
    }

    /// The length of `[==[` at the current position (with `open`), or 0.
    std::size_t bracket_open() const {
        if (pos_ >= text_.size() || text_[pos_] != '[') {
            return 0;
        }
        std::size_t i = pos_ + 1;
        while (i < text_.size() && text_[i] == '=') {
            ++i;
        }
        return i < text_.size() && text_[i] == '[' ? i + 1 - pos_ : 0;
    }

    Result<std::string> bracket(std::size_t open_length) {
        const std::string close = "]" + std::string(open_length - 2, '=') + "]";
        const auto start = pos_;
        for (std::size_t i = 0; i < open_length; ++i) {
            advance();
        }
        // A newline right after the opening bracket isn't part of the content.
        if (pos_ < text_.size() && text_[pos_] == '\n') {
            advance();
        }
        const auto end = text_.find(close, pos_);
        if (end == std::string_view::npos) {
            return fail_from(start, "never closed", "line {}: unterminated bracket `{}`", line_,
                             std::string(open_length, '['));
        }
        std::string out{text_.substr(pos_, end - pos_)};
        while (pos_ < end + close.size()) {
            advance();
        }
        return out;
    }

    Result<void> skip_space_and_comments() {
        while (pos_ < text_.size()) {
            const char c = text_[pos_];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                advance();
            } else if (c == '#') {
                advance();
                if (const auto open = bracket_open(); open != 0) {
                    if (auto skipped = bracket(open); !skipped) {
                        return std::unexpected(skipped.error());
                    }
                } else {
                    while (pos_ < text_.size() && text_[pos_] != '\n') {
                        ++pos_;
                    }
                }
            } else {
                return {};
            }
        }
        return {};
    }

    Result<void> arguments(std::vector<CMakeArgument>& out) {
        int depth = 0;
        const auto open_line = line_;
        const auto open = pos_ - 1; // the `(` before the arguments
        while (true) {
            if (auto skipped = skip_space_and_comments(); !skipped) {
                return skipped;
            }
            if (pos_ >= text_.size()) {
                return fail_from(open, "never closed", "line {}: missing `)`", open_line);
            }
            const char c = text_[pos_];
            if (c == ')') {
                advance();
                if (depth == 0) {
                    return {};
                }
                --depth;
                out.push_back({.text = ")", .quoted = false});
            } else if (c == '(') {
                advance();
                ++depth;
                out.push_back({.text = "(", .quoted = false});
            } else if (c == '"') {
                auto text = quoted();
                if (!text) {
                    return std::unexpected(text.error());
                }
                out.push_back({.text = std::move(*text), .quoted = true});
            } else if (const auto length = bracket_open(); length != 0) {
                auto text = bracket(length);
                if (!text) {
                    return std::unexpected(text.error());
                }
                out.push_back({.text = std::move(*text), .quoted = true});
            } else {
                out.push_back({.text = unquoted(), .quoted = false});
            }
        }
    }

    Result<std::string> quoted() {
        const auto start_line = line_;
        const auto start = pos_;
        advance(); // "
        std::string out;
        while (pos_ < text_.size() && text_[pos_] != '"') {
            if (text_[pos_] == '\\' && pos_ + 1 < text_.size()) {
                advance();
                const char e = text_[pos_];
                advance();
                switch (e) {
                case '\n': break; // a line continuation
                case 'n': out += '\n'; break;
                case 't': out += '\t'; break;
                case 'r': out += '\r'; break;
                case ';': out += "\\;"; break; // kept: it's not a list separator
                default: out += e;
                }
                continue;
            }
            out += text_[pos_];
            advance();
        }
        if (pos_ >= text_.size()) {
            return fail_from(start, "never closed", "line {}: unterminated string", start_line);
        }
        advance(); // "
        return out;
    }

    std::string unquoted() {
        std::string out;
        while (pos_ < text_.size()) {
            const char c = text_[pos_];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '(' || c == ')' || c == '#') {
                break;
            }
            if (c == '"') {
                // Legacy `A="b c"`: the quotes stay in the value, spaces and all (as CMake
                // does: `-DA="b c"` defines a string).
                out += '"';
                advance();
                while (pos_ < text_.size() && text_[pos_] != '"') {
                    out += text_[pos_];
                    advance();
                }
                if (pos_ < text_.size()) {
                    out += '"';
                    advance();
                }
                continue;
            }
            if (c == '\\' && pos_ + 1 < text_.size()) {
                advance();
                if (text_[pos_] == ';') {
                    out += '\\'; // kept: it's not a list separator
                }
                out += text_[pos_];
                advance();
                continue;
            }
            out += c;
            advance();
        }
        return out;
    }
};

/// `not(x)`, or `x` when `term` is already `not(x)`.
std::string negate(const std::string& term) {
    if (term.starts_with("not(") && term.ends_with(")")) {
        // Only when the parentheses enclose the whole term: not(a), not(b) isn't one.
        int depth = 0;
        for (std::size_t i = 3; i < term.size(); ++i) {
            depth += term[i] == '(' ? 1 : term[i] == ')' ? -1 : 0;
            if (depth == 0 && i + 1 < term.size()) {
                return std::format("not({})", term);
            }
        }
        return term.substr(4, term.size() - 5);
    }
    return std::format("not({})", term);
}

/// A `cfg(...)` for simple CMake platform conditions (`WIN32`, `NOT APPLE`, ...).
std::optional<std::string> cmake_platform(const std::vector<std::string>& condition) {
    if (condition.empty()) {
        return std::nullopt;
    }
    if (condition.size() >= 2 && upper(condition.front()) == "NOT") {
        auto inner = cmake_platform({condition.begin() + 1, condition.end()});
        return inner ? std::optional{negate(*inner)} : std::nullopt;
    }
    if (condition.size() == 1) {
        const auto& word = condition.front();
        if (word == "WIN32") {
            return "windows";
        }
        if (word == "UNIX") {
            return "unix";
        }
        if (word == "APPLE") {
            return "target_os = \"macos\"";
        }
        if (word == "LINUX") {
            return "target_os = \"linux\"";
        }
        if (word == "ANDROID") {
            return "target_os = \"android\"";
        }
        return std::nullopt;
    }
    if (condition.size() == 3 && (condition[0] == "CMAKE_SYSTEM_NAME" || condition[0] == "${CMAKE_SYSTEM_NAME}") &&
        upper(condition[1]) == "STREQUAL") {
        const auto& os = condition[2];
        if (os == "Windows") {
            return "windows";
        }
        if (os == "Linux" || os == "Darwin" || os == "Android" || os == "FreeBSD") {
            return std::format("target_os = \"{}\"", os == "Darwin" ? "macos" : lower(os));
        }
    }
    return std::nullopt;
}

bool mentions_testing(const std::vector<std::string>& condition) {
    return std::ranges::any_of(condition, [](const std::string& word) {
        const auto w = upper(word);
        return w.find("TEST") != std::string::npos;
    });
}

/// What the scanner knows about one `add_executable`/`add_library`.
struct CMakeTarget {
    std::string name;
    bool library = false;
    std::string type; ///< STATIC, SHARED, MODULE, OBJECT, INTERFACE or "" (the default).
    std::vector<path> sources;
    std::vector<std::string> globs; ///< file(GLOB) patterns, relative to the package.
    bool test = false;
    std::string file;
    int line = 0;
};

/// One open `if`/`foreach`/`while` block.
struct Block {
    std::string command; ///< "if", "foreach", "while"
    std::vector<std::string> condition;
    std::optional<std::string> platform; ///< The `cfg(...)` the branch is known to mean.
    bool testing = false;                ///< The branch only builds tests.
    bool understood = false;             ///< Commands inside apply (with `platform`/`testing`).
};

class CMakeScanner {
public:
    CMakeScanner(path package_dir, Draft& draft) : package_dir_(std::move(package_dir)), draft_(draft) {}

    Result<void> scan(const path& file, std::map<std::string, std::string> variables, bool testing_dir) {
        auto text = fs::read_file(file);
        if (!text) {
            return std::unexpected(text.error());
        }
        auto commands = tokenize_cmake(*text);
        if (!commands) {
            return std::unexpected(std::move(commands)
                                       .error()
                                       .in_source(file.string(), *text)
                                       .with_context(std::format("`{}`", file.string())));
        }
        const auto dir = file.parent_path();
        const auto shown = relative(file);
        draft_.sources.push_back(shown);
        variables["CMAKE_CURRENT_SOURCE_DIR"] = dir.generic_string();
        variables["CMAKE_CURRENT_LIST_DIR"] = dir.generic_string();
        variables["CMAKE_CURRENT_LIST_FILE"] = file.generic_string();
        if (!variables.contains("CMAKE_SOURCE_DIR")) {
            variables["CMAKE_SOURCE_DIR"] = dir.generic_string();
            variables["PROJECT_SOURCE_DIR"] = dir.generic_string();
        }
        Frame frame{.file = shown, .dir = dir, .variables = std::move(variables), .blocks = {}, .testing = testing_dir};
        int skip_depth = 0; // inside function()/macro() definitions
        for (const auto& command : *commands) {
            if (command.name == "function" || command.name == "macro") {
                if (skip_depth == 0 && !command.arguments.empty()) {
                    functions_.insert(lower(command.arguments.front().text));
                }
                ++skip_depth;
                continue;
            }
            if (command.name == "endfunction" || command.name == "endmacro") {
                skip_depth = std::max(0, skip_depth - 1);
                continue;
            }
            if (skip_depth > 0) {
                continue;
            }
            if (auto done = run(frame, command); !done) {
                return done;
            }
        }
        return {};
    }

    /// Turns what was scanned into the draft's package, targets and dependencies.
    void finish();

private:
    struct Frame {
        std::string file;
        path dir;
        std::map<std::string, std::string> variables;
        std::vector<Block> blocks;
        bool testing = false; ///< A directory added only for tests.
    };

    path package_dir_;
    Draft& draft_;
    std::vector<CMakeTarget> targets_;
    std::set<std::string> test_names_; ///< Executables run by add_test() and friends.
    std::set<std::string> functions_;
    std::map<std::string, std::size_t> deps_; ///< normalized name -> index in draft_.dependencies
    /// `pkg_check_modules(<PREFIX> ...)`: PREFIX -> the key in deps_, so `PkgConfig::<PREFIX>` finds it.
    std::map<std::string, std::string> pkg_prefixes_;
    /// Which dependency each target links: (target, dependency index, linked in a test-only
    /// block). Sorted out in finish(), once add_test() has said which targets are tests.
    struct Link {
        std::string target;
        std::size_t dependency = 0;
        bool test = false;
    };
    std::vector<Link> links_;
    std::vector<std::pair<std::string, std::string>> cache_sets_; ///< set(... CACHE ...) and option()
    std::set<std::string> ignored_;                               ///< Other commands, for one note.
    std::set<std::string> flag_notes_;
    std::vector<int> cxx_standards_;
    std::vector<int> c_standards_;
    bool seen_project_ = false;
    std::optional<std::string> public_include_;

    std::string relative(const path& p) const {
        const auto rel = p.lexically_normal().lexically_relative(package_dir_.lexically_normal());
        return rel.empty() ? p.generic_string() : rel.generic_string();
    }

    void note(const Frame& frame, const CMakeCommand& command, std::string what) {
        draft_.notes.push_back(std::format("{}:{}: {}", frame.file, command.line, std::move(what)));
    }

    /// `${VAR}` and `$ENV{VAR}` expansion; unknown variables stay as they are, so they
    /// can be reported instead of silently becoming empty.
    std::string expand(const Frame& frame, std::string text, int depth = 0) const {
        if (depth > 16) {
            return text;
        }
        std::size_t search = 0;
        while (true) {
            const auto open = text.find("${", search);
            if (open == std::string::npos) {
                return text;
            }
            // The innermost reference first: ${${X}_DIR}.
            const auto close = text.find('}', open);
            const auto inner = text.find("${", open + 2);
            if (close == std::string::npos) {
                return text;
            }
            if (inner != std::string::npos && inner < close) {
                const auto expanded = expand(frame, text.substr(inner), depth + 1);
                text = text.substr(0, inner) + expanded;
                if (expanded.find("${", 0) == 0) {
                    search = open + 2; // couldn't resolve the inner one
                }
                continue;
            }
            const auto name = text.substr(open + 2, close - open - 2);
            const auto it = frame.variables.find(name);
            if (it == frame.variables.end()) {
                search = close + 1;
                continue;
            }
            text = text.substr(0, open) + it->second + text.substr(close + 1);
            search = open + it->second.size();
        }
    }

    /// Arguments after expansion, unquoted ones split into list elements.
    std::vector<std::string> values(const Frame& frame, const CMakeCommand& command) const {
        std::vector<std::string> out;
        for (const auto& arg : command.arguments) {
            auto text = expand(frame, arg.text);
            if (arg.quoted) {
                out.push_back(std::move(text));
                continue;
            }
            std::size_t start = 0;
            while (start <= text.size()) {
                auto end = text.find(';', start);
                while (end != std::string::npos && end > 0 && text[end - 1] == '\\') {
                    end = text.find(';', end + 1);
                }
                auto item = text.substr(start, end == std::string::npos ? std::string::npos : end - start);
                if (!item.empty()) {
                    out.push_back(std::move(item));
                }
                if (end == std::string::npos) {
                    break;
                }
                start = end + 1;
            }
        }
        return out;
    }

    static std::string join(const std::vector<std::string>& items, std::string_view separator) {
        std::string out;
        for (std::size_t i = 0; i < items.size(); ++i) {
            out += (i == 0 ? "" : std::string{separator}) + items[i];
        }
        return out;
    }

    static bool unresolved(std::string_view text) {
        return text.find("${") != std::string_view::npos || text.find("$ENV{") != std::string_view::npos;
    }

    static bool generator_expression(std::string_view text) { return text.find("$<") != std::string_view::npos; }

    /// `$<BUILD_INTERFACE:x>` is `x`; `$<INSTALL_INTERFACE:...>` is nothing; anything
    /// else with `$<` stays (and is reported by the caller).
    static std::optional<std::string> strip_interface(std::string text) {
        if (text.starts_with("$<BUILD_INTERFACE:") && text.ends_with(">")) {
            return text.substr(18, text.size() - 19);
        }
        if (text.starts_with("$<INSTALL_INTERFACE:")) {
            return std::nullopt;
        }
        return text;
    }

    path absolute(const Frame& frame, std::string_view item) const {
        const path p{std::string{item}};
        return (p.is_absolute() ? p : frame.dir / p).lexically_normal();
    }

    /// The innermost block's meaning: nothing (top level), or why it's skipped.
    struct Context {
        bool skip = false;
        std::string why; ///< For notes: "inside `if(...)`".
        std::optional<std::string> platform;
        bool testing = false;
    };

    Context context(const Frame& frame) const {
        Context out;
        out.testing = frame.testing;
        std::vector<std::string> platforms;
        for (const auto& block : frame.blocks) {
            if (!block.understood) {
                out.skip = true;
                out.why = std::format("inside `{}({})`", block.command, join(block.condition, " "));
                return out;
            }
            out.testing = out.testing || block.testing;
            if (block.platform) {
                platforms.push_back(*block.platform);
            }
        }
        if (!platforms.empty()) {
            out.platform = cfg_all(platforms);
        }
        return out;
    }

    CMakeTarget* find_target(std::string_view name) {
        const auto it = std::ranges::find(targets_, name, &CMakeTarget::name);
        return it == targets_.end() ? nullptr : &*it;
    }

    DependencyDraft& dependency(const std::string& name, DependencyDraft::Source source, const Context& ctx) {
        const auto key = normalized(name);
        if (const auto it = deps_.find(key); it != deps_.end()) {
            auto& existing = draft_.dependencies[it->second];
            // Declared again outside a test-only or platform block: it's a normal one.
            existing.dev = existing.dev && ctx.testing;
            if (!ctx.platform) {
                existing.platform.reset();
            }
            return existing;
        }
        DependencyDraft dep;
        dep.name = package_name(lower(name)).value_or("dep");
        dep.source = source;
        dep.dev = ctx.testing;
        dep.platform = ctx.platform;
        deps_[key] = draft_.dependencies.size();
        draft_.dependencies.push_back(std::move(dep));
        return draft_.dependencies.back();
    }

    Result<void> run(Frame& frame, const CMakeCommand& command);
    void block_command(Frame& frame, const CMakeCommand& command);
    void project(Frame& frame, const CMakeCommand& command);
    void set_variable(Frame& frame, const CMakeCommand& command);
    void find_package(const Frame& frame, const CMakeCommand& command, const Context& ctx);
    void pkg_check_modules(const Frame& frame, const CMakeCommand& command, const Context& ctx);
    void fetch_content(const Frame& frame, const CMakeCommand& command, const Context& ctx);
    void cpm_add_package(const Frame& frame, const CMakeCommand& command, const Context& ctx);
    Result<void> add_subdirectory(Frame& frame, const CMakeCommand& command, const Context& ctx);
    void add_target(const Frame& frame, const CMakeCommand& command, const Context& ctx, bool library);
    void target_sources(const Frame& frame, const CMakeCommand& command);
    void link_libraries(const Frame& frame, const CMakeCommand& command, bool test, std::size_t first,
                        const std::string& target, const std::optional<std::string>& platform);
    void definitions(const Frame& frame, const CMakeCommand& command, std::size_t first);
    void options(const Frame& frame, const CMakeCommand& command, std::size_t first, bool link);
    void include_directories(const Frame& frame, const CMakeCommand& command, std::size_t first, bool public_dir);
    void standard_from(std::string_view feature_or_flag);
    void git_dependency(const Context& ctx, const std::string& name, std::string url, std::string ref,
                        std::vector<std::string> options);
};

void CMakeScanner::block_command(Frame& frame, const CMakeCommand& command) {
    const auto words = values(frame, command);
    if (command.name == "if") {
        Block block{.command = "if", .condition = words, .platform = {}, .testing = false, .understood = false};
        if (auto platform = cmake_platform(words)) {
            block.platform = std::move(platform);
            block.understood = true;
        } else if (mentions_testing(words)) {
            block.testing = true;
            block.understood = true;
        }
        frame.blocks.push_back(std::move(block));
    } else if (command.name == "elseif") {
        if (!frame.blocks.empty()) {
            auto& block = frame.blocks.back();
            block.condition = words;
            block.condition.insert(block.condition.begin(), "elseif");
            block.platform.reset();
            block.testing = false;
            block.understood = false;
        }
    } else if (command.name == "else") {
        if (!frame.blocks.empty()) {
            auto& block = frame.blocks.back();
            // The other side of `if(WIN32)` is `not(windows)`; of anything else, unknown.
            if (block.platform && block.condition.front() != "elseif") {
                block.platform = negate(*block.platform);
                block.condition.insert(block.condition.begin(), "else of");
            } else {
                block.condition.insert(block.condition.begin(), "else of");
                block.platform.reset();
                block.understood = false;
            }
            block.testing = false;
        }
    } else if (command.name == "endif" || command.name == "endforeach" || command.name == "endwhile") {
        if (!frame.blocks.empty()) {
            frame.blocks.pop_back();
        }
    } else { // foreach, while: their bodies would need evaluating
        frame.blocks.push_back(
            {.command = command.name, .condition = words, .platform = {}, .testing = false, .understood = false});
    }
}

Result<void> CMakeScanner::run(Frame& frame, const CMakeCommand& command) {
    const auto& name = command.name;
    if (name == "if" || name == "elseif" || name == "else" || name == "endif" || name == "foreach" ||
        name == "endforeach" || name == "while" || name == "endwhile") {
        block_command(frame, command);
        return {};
    }
    const auto ctx = context(frame);
    static const std::set<std::string, std::less<>> kRelevant{
        "find_package",
        "fetchcontent_declare",
        "cpmaddpackage",
        "pkg_check_modules",
        "pkg_search_module",
        "add_subdirectory",
        "add_executable",
        "add_library",
        "target_sources",
        "target_link_libraries",
        "target_compile_definitions",
        "target_compile_options",
        "target_compile_features",
        "target_include_directories",
        "target_link_options",
        "add_compile_definitions",
        "add_definitions",
        "add_compile_options",
        "add_link_options",
        "include_directories",
        "link_libraries",
        "set_target_properties",
    };
    if (ctx.skip) {
        if (kRelevant.contains(name)) {
            const auto words = values(frame, command);
            note(frame, command,
                 std::format(
                     "`{}({})` {} was not imported; cx doesn't evaluate conditions", name,
                     join(std::vector(words.begin(), words.begin() + std::min<std::ptrdiff_t>(3, std::ssize(words))),
                          " "),
                     ctx.why));
        }
        return {};
    }
    // Inside `if(WIN32)` and the like, only dependencies can be platform-specific in cx.
    if (ctx.platform && kRelevant.contains(name) && name != "find_package" && name != "fetchcontent_declare" &&
        name != "cpmaddpackage" && name != "target_link_libraries" && name != "pkg_check_modules" &&
        name != "pkg_search_module") {
        note(frame, command,
             std::format("`{}(...)` for `cfg({})` was not imported: cx has no platform-specific build settings; "
                         "use a toolchain file or `[target.<triple>]`",
                         name, *ctx.platform));
        return {};
    }

    if (name == "project") {
        project(frame, command);
    } else if (name == "set" || name == "option" || name == "list") {
        set_variable(frame, command);
    } else if (name == "find_package") {
        find_package(frame, command, ctx);
    } else if (name == "pkg_check_modules" || name == "pkg_search_module") {
        pkg_check_modules(frame, command, ctx);
    } else if (name == "fetchcontent_declare") {
        fetch_content(frame, command, ctx);
    } else if (name == "cpmaddpackage") {
        cpm_add_package(frame, command, ctx);
    } else if (name == "add_subdirectory") {
        return add_subdirectory(frame, command, ctx);
    } else if (name == "add_executable" || name == "add_library") {
        add_target(frame, command, ctx, name == "add_library");
    } else if (name == "target_sources") {
        target_sources(frame, command);
    } else if (name == "target_link_libraries" || name == "link_libraries") {
        const bool per_target = name == "target_link_libraries";
        const auto words = values(frame, command);
        const auto* target = per_target && !words.empty() ? find_target(words.front()) : nullptr;
        if (per_target && target == nullptr) {
            return {}; // links of a target that isn't the package's (e.g. a dependency's)
        }
        link_libraries(frame, command, ctx.testing || (target != nullptr && target->test), per_target ? 1 : 0,
                       target != nullptr ? target->name : std::string{}, ctx.platform);
    } else if (name == "target_compile_definitions" || name == "add_compile_definitions" || name == "add_definitions") {
        definitions(frame, command, name == "target_compile_definitions" ? 1 : 0);
    } else if (name == "target_compile_options" || name == "add_compile_options") {
        options(frame, command, name == "target_compile_options" ? 1 : 0, false);
    } else if (name == "target_link_options" || name == "add_link_options") {
        options(frame, command, name == "target_link_options" ? 1 : 0, true);
    } else if (name == "target_include_directories" || name == "include_directories") {
        include_directories(frame, command, name == "target_include_directories" ? 1 : 0,
                            name == "target_include_directories");
    } else if (name == "target_compile_features") {
        for (const auto& word : values(frame, command)) {
            standard_from(word);
        }
    } else if (name == "set_target_properties") {
        const auto words = values(frame, command);
        for (std::size_t i = 0; i + 1 < words.size(); ++i) {
            if (words[i] == "CXX_STANDARD") {
                standard_from("cxx_std_" + words[i + 1]);
            } else if (words[i] == "C_STANDARD") {
                standard_from("c_std_" + words[i + 1]);
            } else if (words[i] == "OUTPUT_NAME") {
                note(frame, command,
                     std::format("`OUTPUT_NAME {}`: cx names a binary after its target; use `[[bin]] name`",
                                 words[i + 1]));
            }
        }
    } else if (name == "add_test") {
        const auto words = values(frame, command);
        const auto command_at = std::ranges::find(words, "COMMAND");
        if (command_at != words.end() && command_at + 1 != words.end()) {
            test_names_.insert(*(command_at + 1));
        } else if (words.size() >= 2 && words.front() != "NAME") {
            test_names_.insert(words[1]);
        }
    } else if (name == "gtest_discover_tests" || name == "gtest_add_tests" || name == "catch_discover_tests" ||
               name == "doctest_discover_tests") {
        if (const auto words = values(frame, command); !words.empty()) {
            test_names_.insert(words.front());
        }
    } else if (name == "include") {
        const auto words = values(frame, command);
        const auto module = words.empty() ? std::string{} : lower(words.front());
        if (module == "ctest") {
            frame.variables["BUILD_TESTING"] = "ON";
        } else if (!words.empty() && module != "fetchcontent" && module != "gnuinstalldirs" &&
                   module != "cmakepackageconfighelpers" && module != "googletest" && module != "catch" &&
                   module != "doctest" && module.find("cpm") == std::string::npos && !module.starts_with("check")) {
            note(frame, command, std::format("`include({})` was not followed", words.front()));
        }
    } else if (name == "configure_file") {
        note(frame, command,
             "`configure_file(...)` was not imported; generate the file with `[[generate]]` or `build.cmake`");
    } else if (name == "add_custom_command" || name == "add_custom_target") {
        note(frame, command,
             std::format("`{}(...)` was not imported; cx runs build steps from `[[generate]]` or `build.cmake`", name));
    } else if (name == "target_precompile_headers") {
        note(frame, command, "`target_precompile_headers(...)` was not imported; cx has no precompiled headers yet");
    } else if (functions_.contains(name)) {
        note(frame, command,
             std::format("`{}(...)` is a function or macro of the project; its body wasn't read", name));
    } else {
        static const std::set<std::string, std::less<>> kQuiet{
            "cmake_minimum_required",
            "cmake_policy",
            "message",
            "install",
            "enable_testing",
            "fetchcontent_makeavailable",
            "fetchcontent_getproperties",
            "fetchcontent_populate",
            "mark_as_advanced",
            "add_dependencies",
            "set_property",
            "get_property",
            "get_filename_component",
            "string",
            "math",
            "unset",
            "export",
            "return",
            "break",
            "continue",
            "write_basic_package_version_file",
            "configure_package_config_file",
            "source_group",
            "set_directory_properties",
            "include_guard",
            "check_ipo_supported",
            "file",
            "list",
        };
        if (name == "file") {
            // file(GLOB var ...) lists sources; remember the patterns for the layout check.
            const auto words = values(frame, command);
            if (words.size() >= 3 && (words[0] == "GLOB" || words[0] == "GLOB_RECURSE")) {
                std::vector<std::string> patterns;
                for (std::size_t i = 2; i < words.size(); ++i) {
                    if (words[i] == "CONFIGURE_DEPENDS" || words[i] == "LIST_DIRECTORIES" || words[i] == "RELATIVE" ||
                        words[i] == "FOLLOW_SYMLINKS" || words[i] == "true" || words[i] == "false") {
                        continue;
                    }
                    patterns.push_back("glob:" + relative(absolute(frame, words[i])));
                }
                frame.variables[words[1]] = join(patterns, ";");
            }
        } else if (!kQuiet.contains(name)) {
            ignored_.insert(name);
        }
    }
    return {};
}

void CMakeScanner::project(Frame& frame, const CMakeCommand& command) {
    const auto words = values(frame, command);
    if (words.empty()) {
        return;
    }
    frame.variables["PROJECT_NAME"] = words.front();
    frame.variables["PROJECT_SOURCE_DIR"] = frame.dir.generic_string();
    frame.variables[words.front() + "_SOURCE_DIR"] = frame.dir.generic_string();
    std::vector<std::string> languages;
    bool in_languages = false;
    std::optional<std::string> version;
    std::optional<std::string> description;
    for (std::size_t i = 1; i < words.size(); ++i) {
        const auto& w = words[i];
        if (w == "VERSION" && i + 1 < words.size()) {
            version = words[++i];
            in_languages = false;
        } else if (w == "DESCRIPTION" && i + 1 < words.size()) {
            description = words[++i];
            in_languages = false;
        } else if (w == "HOMEPAGE_URL" && i + 1 < words.size()) {
            ++i;
            in_languages = false;
        } else if (w == "LANGUAGES") {
            in_languages = true;
        } else if (in_languages || i == 1 || !languages.empty()) {
            languages.push_back(upper(w));
        }
    }
    if (version) {
        frame.variables["PROJECT_VERSION"] = *version;
    }
    if (seen_project_) {
        return; // a subdirectory's project(): the package is the top one
    }
    seen_project_ = true;
    draft_.name = words.front();
    if (version) {
        if (auto semver = semver_of(*version)) {
            draft_.version = *semver;
            if (*semver != *version) {
                note(frame, command,
                     std::format("version `{}` became `{}` (cx versions are semver)", *version, *semver));
            }
        } else {
            note(frame, command,
                 std::format("version `{}` is not a version cx can use; set `package.version`", *version));
        }
    }
    draft_.description = description;
    const bool cxx = std::ranges::contains(languages, "CXX");
    const bool c = std::ranges::contains(languages, "C");
    if (c && !cxx) {
        draft_.language = Language::C;
    } else if (cxx || languages.empty() || std::ranges::contains(languages, "NONE")) {
        draft_.language = Language::Cxx;
    }
    for (const auto& language : languages) {
        if (language != "C" && language != "CXX" && language != "NONE") {
            note(
                frame, command,
                std::format("language `{}` was not imported; cx packages are C or C++ (`package.language`)", language));
        }
    }
}

void CMakeScanner::set_variable(Frame& frame, const CMakeCommand& command) {
    const auto words = values(frame, command);
    if (words.empty()) {
        return;
    }
    if (command.name == "option") {
        if (!frame.variables.contains(words.front())) {
            frame.variables[words.front()] = words.size() >= 3 ? words[2] : "OFF";
        }
        return;
    }
    if (command.name == "list") {
        if (words.size() >= 2 && (words[0] == "APPEND" || words[0] == "PREPEND")) {
            std::vector<std::string> items(words.begin() + 2, words.end());
            auto& value = frame.variables[words[1]];
            const auto added = join(items, ";");
            if (value.empty()) {
                value = added;
            } else if (!added.empty()) {
                value = words[0] == "APPEND" ? value + ";" + added : added + ";" + value;
            }
        }
        return;
    }
    const auto& variable = words.front();
    std::vector<std::string> items;
    bool cache = false;
    for (std::size_t i = 1; i < words.size(); ++i) {
        if (words[i] == "CACHE") {
            cache = true;
            break;
        }
        if (words[i] == "PARENT_SCOPE") {
            break;
        }
        items.push_back(words[i]);
    }
    const auto value = join(items, ";");
    if (variable == "CMAKE_CXX_STANDARD") {
        standard_from("cxx_std_" + value);
    } else if (variable == "CMAKE_C_STANDARD") {
        standard_from("c_std_" + value);
    } else if (variable == "CMAKE_CXX_FLAGS" || variable == "CMAKE_C_FLAGS") {
        std::vector<std::string> flags;
        for (const auto& flag : split_spaces(value)) {
            if (!flag.empty() && !flag.starts_with("${")) {
                flags.push_back(flag);
            }
        }
        CMakeCommand as_options{.name = "add_compile_options", .arguments = {}, .line = command.line};
        for (const auto& flag : flags) {
            as_options.arguments.push_back({.text = flag, .quoted = true});
        }
        options(frame, as_options, 0, false);
    }
    // A cache variable or an uppercase setting is a candidate option of a dependency.
    if (cache || (variable == upper(variable) && !variable.starts_with("CMAKE_"))) {
        cache_sets_.emplace_back(variable, value);
    }
    if (cache && frame.variables.contains(variable)) {
        return; // set(... CACHE ...) doesn't replace a normal variable
    }
    if (items.empty()) {
        frame.variables.erase(variable);
    } else {
        frame.variables[variable] = value;
    }
}

void CMakeScanner::standard_from(std::string_view feature_or_flag) {
    const auto take = [](std::string_view digits) -> std::optional<int> {
        int value = 0;
        if (digits.empty() || digits.size() > 2) {
            return std::nullopt;
        }
        for (char c : digits) {
            if (c < '0' || c > '9') {
                return std::nullopt;
            }
            value = value * 10 + (c - '0');
        }
        return value;
    };
    for (auto [prefix, list] :
         std::array<std::pair<std::string_view, std::vector<int>*>, 6>{{{"cxx_std_", &cxx_standards_},
                                                                        {"-std=c++", &cxx_standards_},
                                                                        {"-std=gnu++", &cxx_standards_},
                                                                        {"/std:c++", &cxx_standards_},
                                                                        {"c_std_", &c_standards_},
                                                                        {"-std=c", &c_standards_}}}) {
        if (feature_or_flag.starts_with(prefix)) {
            if (auto value = take(feature_or_flag.substr(prefix.size()))) {
                list->push_back(*value);
            }
            return;
        }
    }
}

void CMakeScanner::find_package(const Frame& frame, const CMakeCommand& command, const Context& ctx) {
    const auto words = values(frame, command);
    if (words.empty()) {
        return;
    }
    const auto& package = words.front();
    if (package == "PkgConfig") {
        return; // cx finds pkg-config itself for `pkg-config` dependencies
    }
    auto& dep = dependency(package, DependencyDraft::Source::System, ctx);
    dep.package = package;
    if (const auto* known = known_package(package); known != nullptr && known->test) {
        dep.dev = true;
    }
    bool components = false;
    static const std::set<std::string, std::less<>> kKeywords{
        "EXACT",           "QUIET",           "REQUIRED", "CONFIG", "MODULE", "NO_MODULE",     "GLOBAL",
        "NO_POLICY_SCOPE", "BYPASS_PROVIDER", "NAMES",    "HINTS",  "PATHS",  "PATH_SUFFIXES", "NO_DEFAULT_PATH"};
    for (std::size_t i = 1; i < words.size(); ++i) {
        const auto& w = words[i];
        if (w == "COMPONENTS") {
            components = true;
        } else if (w == "OPTIONAL_COMPONENTS") {
            components = false;
        } else if (kKeywords.contains(w)) {
            if (w == "NAMES" || w == "HINTS" || w == "PATHS" || w == "PATH_SUFFIXES") {
                break;
            }
        } else if (i == 1 && !w.empty() && std::isdigit(static_cast<unsigned char>(w.front())) != 0) {
            dep.version = w;
        } else if (components || (i >= 2 && words[i - 1] == "REQUIRED")) {
            // `find_package(Qt6 REQUIRED Core)`: what follows REQUIRED is components too.
            add_unique(dep.components, w);
            components = true;
        }
    }
}

void CMakeScanner::pkg_check_modules(const Frame& frame, const CMakeCommand& command, const Context& ctx) {
    const auto words = values(frame, command);
    if (words.size() < 2) {
        return;
    }
    static const std::set<std::string, std::less<>> kKeywords{
        "REQUIRED", "QUIET", "NO_CMAKE_PATH", "NO_CMAKE_ENVIRONMENT_PATH", "IMPORTED_TARGET", "GLOBAL"};
    std::vector<std::string> modules;
    for (std::size_t i = 1; i < words.size(); ++i) {
        if (!kKeywords.contains(words[i])) {
            modules.push_back(words[i]);
        }
    }
    const bool imported = std::ranges::contains(words, std::string{"IMPORTED_TARGET"});
    if (command.name == "pkg_search_module" || modules.size() != 1) {
        note(frame, command,
             std::format("`{}({} ...)` was not imported: cx takes one pkg-config module per dependency; add each as "
                         "`<name> = {{ system = true, pkg-config = \"<module>\" }}`",
                         command.name, words.front()));
        return;
    }
    // "gtk4>=4.10" or "gtk4 >= 4.10": the module, then cx's requirement.
    auto module = modules.front();
    std::optional<std::string> version;
    if (const auto op = module.find_first_of("<>="); op != std::string::npos) {
        version = module.substr(op);
        module = module.substr(0, op);
        if (version->starts_with('=') && !version->starts_with("==")) {
            *version = "=" + version->substr(1);
        }
    }
    auto& dep = dependency(module, DependencyDraft::Source::System, ctx);
    dep.pkg_config = module;
    dep.package.clear();
    dep.version = version;
    pkg_prefixes_[words.front()] = normalized(module);
    if (!imported) {
        note(frame, command,
             std::format("`pkg_check_modules({} ...)` has no IMPORTED_TARGET; cx links `{}` itself, so uses of "
                         "`${{{}_LIBRARIES}}` and friends were not imported",
                         words.front(), module, words.front()));
    }
}

void CMakeScanner::git_dependency(const Context& ctx, const std::string& name, std::string url, std::string ref,
                                  std::vector<std::string> opts) {
    auto& dep = dependency(name, DependencyDraft::Source::Git, ctx);
    dep.source = DependencyDraft::Source::Git;
    dep.url = std::move(url);
    const bool commit = ref.size() >= 7 && ref.size() <= 40 && std::ranges::all_of(ref, [](char c) {
                            return std::isxdigit(static_cast<unsigned char>(c)) != 0;
                        });
    if (ref.empty()) {
        dep.comments.push_back("TODO: no GIT_TAG: pin a `tag` or `rev` (without one, cx follows the default branch)");
    } else if (commit) {
        dep.rev = ref;
    } else if (ref == "main" || ref == "master" || ref == "develop" || ref.starts_with("release/")) {
        dep.branch = ref;
    } else {
        dep.tag = ref;
    }
    for (auto& option : opts) {
        add_unique(dep.options, std::move(option));
    }
    if (const auto* known = known_package(name); known != nullptr && known->test) {
        dep.dev = true;
    }
}

void CMakeScanner::fetch_content(const Frame& frame, const CMakeCommand& command, const Context& ctx) {
    const auto words = values(frame, command);
    if (words.empty()) {
        return;
    }
    std::string url;
    std::string ref;
    for (std::size_t i = 1; i + 1 < words.size(); ++i) {
        if (words[i] == "GIT_REPOSITORY") {
            url = words[++i];
        } else if (words[i] == "GIT_TAG") {
            ref = words[++i];
        } else if (words[i] == "URL") {
            url = words[++i];
        } else if (words[i] == "SOURCE_SUBDIR") {
            note(frame, command,
                 std::format("`{}`: `SOURCE_SUBDIR {}` was not imported; cx builds a git dependency from its top "
                             "directory",
                             words.front(), words[i + 1]));
            ++i;
        }
    }
    // A GitHub release archive is the same as the tag's git checkout.
    static constexpr std::string_view kArchive = "/archive/refs/tags/";
    if (const auto at = url.find(kArchive); at != std::string::npos && url.starts_with("https://github.com/")) {
        auto tag = url.substr(at + kArchive.size());
        for (std::string_view ext : {".tar.gz", ".tar.xz", ".tar.bz2", ".zip", ".tgz"}) {
            if (tag.ends_with(ext)) {
                tag.resize(tag.size() - ext.size());
                break;
            }
        }
        ref = tag;
        url = url.substr(0, at);
    } else if (!url.empty() && ref.empty() && !url.ends_with(".git") && url.find("github.com") == std::string::npos &&
               std::ranges::contains(words, "URL")) {
        note(frame, command,
             std::format("`FetchContent_Declare({} URL {})` was not imported: cx fetches dependencies with git; "
                         "add it with `git = \"...\"` and a `tag`",
                         words.front(), url));
        return;
    }
    if (url.empty()) {
        note(frame, command,
             std::format("`FetchContent_Declare({})` has no GIT_REPOSITORY; it was not imported", words.front()));
        return;
    }
    git_dependency(ctx, words.front(), url, ref, {});
}

void CMakeScanner::cpm_add_package(const Frame& frame, const CMakeCommand& command, const Context& ctx) {
    const auto words = values(frame, command);
    if (words.empty()) {
        return;
    }
    std::string name;
    std::string url;
    std::string ref;
    std::string version;
    std::vector<std::string> opts;
    const auto shorthand = [&](std::string spec) {
        // gh:owner/repo@1.2.3#tag, gl:..., bb:...
        std::string host;
        if (spec.starts_with("gh:")) {
            host = "https://github.com/";
        } else if (spec.starts_with("gl:")) {
            host = "https://gitlab.com/";
        } else if (spec.starts_with("bb:")) {
            host = "https://bitbucket.org/";
        } else {
            return false;
        }
        spec.erase(0, 3);
        if (const auto hash = spec.find('#'); hash != std::string::npos) {
            ref = spec.substr(hash + 1);
            spec.resize(hash);
        }
        if (const auto at = spec.find('@'); at != std::string::npos) {
            version = spec.substr(at + 1);
            spec.resize(at);
        }
        url = host + spec;
        name = spec.substr(spec.find('/') + 1);
        return true;
    };
    if (words.size() == 1 && shorthand(words.front())) {
        // done
    } else {
        for (std::size_t i = 0; i + 1 < words.size(); ++i) {
            const auto& w = words[i];
            if (w == "NAME") {
                name = words[++i];
            } else if (w == "GITHUB_REPOSITORY") {
                url = "https://github.com/" + words[++i];
            } else if (w == "GITLAB_REPOSITORY") {
                url = "https://gitlab.com/" + words[++i];
            } else if (w == "GIT_REPOSITORY") {
                url = words[++i];
            } else if (w == "GIT_TAG") {
                ref = words[++i];
            } else if (w == "VERSION") {
                version = words[++i];
            } else if (w == "URI") {
                shorthand(words[++i]);
            } else if (w == "OPTIONS") {
                for (++i; i < words.size(); ++i) {
                    const auto space = words[i].find(' ');
                    if (space == std::string::npos) {
                        --i;
                        break;
                    }
                    opts.push_back(words[i].substr(0, space) + "=" + words[i].substr(space + 1));
                }
            }
        }
    }
    if (name.empty() && !url.empty()) {
        name = url.substr(url.find_last_of('/') + 1);
        if (name.ends_with(".git")) {
            name.resize(name.size() - 4);
        }
    }
    if (url.empty() || name.empty()) {
        note(frame, command, "`CPMAddPackage(...)` without a git repository was not imported");
        return;
    }
    if (ref.empty() && !version.empty()) {
        ref = "v" + version; // CPM's default tag for a VERSION
    }
    git_dependency(ctx, name, url, ref, std::move(opts));
}

Result<void> CMakeScanner::add_subdirectory(Frame& frame, const CMakeCommand& command, const Context& ctx) {
    const auto words = values(frame, command);
    if (words.empty()) {
        return {};
    }
    const auto dir = absolute(frame, words.front());
    const auto file = dir / "CMakeLists.txt";
    if (!fs::is_regular_file(file)) {
        note(frame, command, std::format("`add_subdirectory({})`: there is no `{}`", words.front(), relative(file)));
        return {};
    }
    // A directory with its own project() is a library brought along (third_party/...):
    // a plain CMake path dependency, linked through the targets it defines.
    auto text = fs::read_file(file);
    if (!text) {
        return std::unexpected(text.error());
    }
    auto commands = tokenize_cmake(*text);
    if (!commands) {
        return std::unexpected(std::move(commands)
                                   .error()
                                   .in_source(file.string(), *text)
                                   .with_context(std::format("`{}`", file.string())));
    }
    const bool own_project = std::ranges::any_of(*commands, [](const CMakeCommand& c) { return c.name == "project"; });
    if (own_project) {
        auto& dep = dependency(dir.filename().string(), DependencyDraft::Source::Path, ctx);
        dep.source = DependencyDraft::Source::Path;
        dep.url = relative(dir);
        // Its library targets, so links to them find this dependency.
        for (const auto& c : *commands) {
            if (c.name == "add_library" && !c.arguments.empty()) {
                const auto& target = c.arguments.front().text;
                deps_.emplace(normalized(target), deps_.at(normalized(dir.filename().string())));
            }
        }
        return {};
    }
    const bool testing = ctx.testing || lower(dir.filename().string()).starts_with("test");
    return scan(file, frame.variables, testing);
}

void CMakeScanner::add_target(const Frame& frame, const CMakeCommand& command, const Context& ctx, bool library) {
    const auto words = values(frame, command);
    if (words.empty()) {
        return;
    }
    if (std::ranges::contains(words, "IMPORTED") || std::ranges::contains(words, "ALIAS")) {
        return;
    }
    CMakeTarget target{.name = words.front(),
                       .library = library,
                       .type = {},
                       .sources = {},
                       .globs = {},
                       .test = ctx.testing,
                       .file = frame.file,
                       .line = command.line};
    for (std::size_t i = 1; i < words.size(); ++i) {
        const auto& w = words[i];
        if (w == "STATIC" || w == "SHARED" || w == "MODULE" || w == "OBJECT" || w == "INTERFACE") {
            target.type = w;
        } else if (w == "WIN32" || w == "MACOSX_BUNDLE" || w == "EXCLUDE_FROM_ALL") {
            continue;
        } else if (w.starts_with("glob:")) {
            target.globs.push_back(w.substr(5));
        } else if (unresolved(w) || generator_expression(w)) {
            note(frame, command, std::format("source `{}` of `{}` was not imported", w, target.name));
        } else {
            target.sources.push_back(absolute(frame, w));
        }
    }
    targets_.push_back(std::move(target));
}

void CMakeScanner::target_sources(const Frame& frame, const CMakeCommand& command) {
    const auto words = values(frame, command);
    if (words.empty()) {
        return;
    }
    auto* target = find_target(words.front());
    if (target == nullptr) {
        return;
    }
    bool file_set = false;
    for (std::size_t i = 1; i < words.size(); ++i) {
        const auto& w = words[i];
        if (w == "PUBLIC" || w == "PRIVATE" || w == "INTERFACE") {
            file_set = false;
        } else if (w == "FILE_SET" || w == "TYPE" || w == "BASE_DIRS" || w == "FILES") {
            file_set = file_set || w == "FILE_SET";
        } else if (file_set) {
            continue; // header and module file sets: cx finds them by its layout
        } else if (w.starts_with("glob:")) {
            target->globs.push_back(w.substr(5));
        } else if (!unresolved(w) && !generator_expression(w)) {
            target->sources.push_back(absolute(frame, w));
        }
    }
}

void CMakeScanner::link_libraries(const Frame& frame, const CMakeCommand& command, bool test, std::size_t first,
                                  const std::string& target, const std::optional<std::string>& platform) {
    const auto words = values(frame, command);
    static const std::set<std::string, std::less<>> kKeywords{"PUBLIC",      "PRIVATE",      "INTERFACE",
                                                              "LINK_PUBLIC", "LINK_PRIVATE", "LINK_INTERFACE_LIBRARIES",
                                                              "debug",       "optimized",    "general"};
    for (std::size_t i = first; i < words.size(); ++i) {
        const auto& item = words[i];
        if (kKeywords.contains(item) || find_target(item) != nullptr) {
            continue;
        }
        if (unresolved(item) || generator_expression(item)) {
            note(frame, command, std::format("link item `{}` was not imported", item));
            continue;
        }
        // A plain library or flag inside if(WIN32) would apply everywhere in [build].
        const bool plain = item.starts_with("-") || item.find("::") == std::string::npos;
        if (platform && plain && deps_.find(normalized(item)) == deps_.end()) {
            note(frame, command,
                 std::format("`{}` is only linked for `cfg({})`, and cx has no platform-specific link settings; it was "
                             "not imported (a `#pragma comment(lib, ...)` or a toolchain file can link it)",
                             item, *platform));
            continue;
        }
        if (item.starts_with("-")) {
            if (item.starts_with("-l") && item.size() > 2) {
                if (!test) {
                    add_unique(draft_.link_libraries, item.substr(2));
                }
            } else if (!test) {
                add_unique(draft_.link_flags, item);
            }
            continue;
        }
        // X::Y belongs to the dependency that provides namespace X; a plain name to the
        // FetchContent/CPM/subdirectory dependency of that name.
        const auto colons = item.find("::");
        const auto owner = colons == std::string::npos ? item : item.substr(0, colons);
        auto it = deps_.find(normalized(owner));
        // PkgConfig::<PREFIX> is the module pkg_check_modules(<PREFIX> ...) found.
        if (owner == "PkgConfig") {
            const auto prefix = pkg_prefixes_.find(item.substr(colons + 2));
            it = prefix != pkg_prefixes_.end() ? deps_.find(prefix->second) : deps_.end();
            if (it != deps_.end()) {
                links_.push_back({.target = target, .dependency = it->second, .test = test});
                continue;
            }
        }
        if (it == deps_.end()) {
            it = std::ranges::find_if(deps_, [&](const auto& entry) {
                const auto& dep = draft_.dependencies[entry.second];
                return !dep.package.empty() && normalized(dep.package) == normalized(owner);
            });
        }
        if (it == deps_.end() && colons != std::string::npos) {
            // Threads::Threads and friends match their find_package by namespace.
            for (const auto& [key, index] : deps_) {
                const auto& dep = draft_.dependencies[index];
                if (const auto* known = known_package(dep.package.empty() ? dep.name : dep.package);
                    known != nullptr && std::string_view{known->targets}.find(item) != std::string_view::npos) {
                    it = deps_.find(key);
                    break;
                }
            }
        }
        if (it == deps_.end()) {
            if (colons != std::string::npos) {
                note(frame, command,
                     std::format("links `{}`, which no find_package, FetchContent or subdirectory provides", item));
            } else if (!test) {
                add_unique(draft_.link_libraries, item); // m, pthread, ws2_32, ...
            }
            continue;
        }
        auto& dep = draft_.dependencies[it->second];
        add_unique(dep.targets, item);
        links_.push_back({.target = target, .dependency = it->second, .test = test});
    }
}

void CMakeScanner::definitions(const Frame& frame, const CMakeCommand& command, std::size_t first) {
    const auto words = values(frame, command);
    if (first == 1 && (words.empty() || find_target(words.front()) == nullptr || find_target(words.front())->test)) {
        return;
    }
    for (std::size_t i = first; i < words.size(); ++i) {
        auto item = words[i];
        if (item == "PUBLIC" || item == "PRIVATE" || item == "INTERFACE") {
            continue;
        }
        if (unresolved(item) || generator_expression(item)) {
            note(frame, command, std::format("definition `{}` was not imported", item));
            continue;
        }
        if (item.starts_with("-D") || item.starts_with("/D")) {
            item.erase(0, 2);
        } else if (command.name == "add_definitions") {
            // add_definitions() also takes other flags.
            CMakeCommand flag{
                .name = "add_compile_options", .arguments = {{.text = item, .quoted = true}}, .line = command.line};
            options(frame, flag, 0, false);
            continue;
        }
        add_unique(draft_.defines, item);
    }
}

void CMakeScanner::options(const Frame& frame, const CMakeCommand& command, std::size_t first, bool link) {
    const auto words = values(frame, command);
    if (first == 1 && (words.empty() || find_target(words.front()) == nullptr || find_target(words.front())->test)) {
        return;
    }
    for (std::size_t i = first; i < words.size(); ++i) {
        const auto& item = words[i];
        if (item == "PUBLIC" || item == "PRIVATE" || item == "INTERFACE" || item == "BEFORE") {
            continue;
        }
        if (unresolved(item) || generator_expression(item)) {
            note(frame, command, std::format("option `{}` was not imported", item));
            continue;
        }
        if (link) {
            add_unique(draft_.link_flags, item);
            continue;
        }
        const auto drop = [&](std::string why) {
            if (flag_notes_.insert(why).second) {
                note(frame, command, std::move(why));
            }
        };
        if (item.starts_with("-std=") || item.starts_with("/std:")) {
            standard_from(item);
        } else if (item.starts_with("-W") || item.starts_with("/W") || item == "-pedantic" ||
                   item == "-pedantic-errors" || item == "/permissive-") {
            drop("warning flags were not imported: cx enables warnings itself (`[build] warnings`)");
        } else if (item.starts_with("-O") || item.starts_with("/O") || item == "-g" || item.starts_with("-g") ||
                   item == "/Zi") {
            drop("optimization and debug flags were not imported: they come from the profile (`cx build --release`, "
                 "`[profile.*]`)");
        } else if (item == "-fPIC") {
            continue; // CMake sets it where it's needed
        } else {
            add_unique(draft_.flags, item);
        }
    }
}

void CMakeScanner::include_directories(const Frame& frame, const CMakeCommand& command, std::size_t first,
                                       bool per_target) {
    const auto words = values(frame, command);
    const CMakeTarget* target = per_target && !words.empty() ? find_target(words.front()) : nullptr;
    if (per_target && (target == nullptr || target->test)) {
        return;
    }
    bool is_public = !per_target;
    for (std::size_t i = first; i < words.size(); ++i) {
        const auto& item = words[i];
        if (item == "PUBLIC" || item == "INTERFACE") {
            is_public = true;
            continue;
        }
        if (item == "PRIVATE") {
            is_public = false;
            continue;
        }
        if (item == "SYSTEM" || item == "BEFORE" || item == "AFTER") {
            continue;
        }
        auto stripped = strip_interface(item);
        if (!stripped) {
            continue;
        }
        if (unresolved(*stripped) || generator_expression(*stripped)) {
            note(frame, command, std::format("include directory `{}` was not imported", item));
            continue;
        }
        const auto dir = relative(absolute(frame, *stripped));
        if (dir == "include" || dir == "src") {
            continue; // cx's own: public headers in include/, private ones next to the sources
        }
        if (dir.starts_with("..")) {
            note(frame, command, std::format("include directory `{}` is outside the package", item));
            continue;
        }
        if (is_public && target != nullptr && target->library && !public_include_) {
            public_include_ = dir;
        }
        add_unique(draft_.include_dirs, dir);
    }
}

void CMakeScanner::finish() {
    // The standard: the newest any target asks for.
    const bool c = draft_.language == Language::C;
    const auto& standards = c ? c_standards_ : cxx_standards_;
    if (!standards.empty()) {
        draft_.standard = std::ranges::max(standards);
    }
    for (auto& target : targets_) {
        if (!target.library && test_names_.contains(target.name)) {
            target.test = true;
        }
    }
    const auto in = [](const std::string& rel, std::string_view dir) {
        return rel == dir || rel.starts_with(std::string{dir} + "/");
    };
    const auto place = [&](const CMakeTarget& target) { return std::format("{}:{}", target.file, target.line); };

    // Libraries: cx compiles every file under src/ into the package's one library.
    std::vector<const CMakeTarget*> libraries;
    for (const auto& target : targets_) {
        if (target.library && !target.test && target.type != "OBJECT") {
            libraries.push_back(&target);
        }
    }
    if (libraries.size() > 1) {
        std::string names;
        for (const auto* lib : libraries) {
            names += (names.empty() ? "`" : ", `") + lib->name + "`";
        }
        draft_.notes.push_back(
            std::format("{}: the libraries {} became one library: a cx package has one; for separate libraries, make a "
                        "workspace with one member each",
                        place(*libraries[1]), names));
    }
    for (const auto* lib : libraries) {
        if (lib->type == "SHARED") {
            draft_.lib_kind = "shared";
        } else if (lib->type == "MODULE") {
            draft_.notes.push_back(std::format("{}: `{}` is a MODULE library (a plugin); cx builds `[lib] kind = "
                                               "\"shared\"` libraries, which you can load the same way",
                                               place(*lib), lib->name));
            draft_.lib_kind = "shared";
        }
        for (const auto& source : lib->sources) {
            const auto rel = relative(source);
            if (!in(rel, "src") && !(is_header(source) && in(rel, "include"))) {
                draft_.notes.push_back(std::format(
                    "{}: `{}`, a source of library `{}`, is not under src/: cx builds the library from src/**; "
                    "move it there",
                    place(*lib), rel, lib->name));
            }
        }
        for (const auto& glob : lib->globs) {
            if (!in(glob, "src")) {
                draft_.notes.push_back(std::format(
                    "{}: library `{}` takes its sources from `{}`; cx builds the library from src/**, so move them "
                    "there",
                    place(*lib), lib->name, glob));
            }
        }
    }
    if (public_include_) {
        draft_.notes.push_back(std::format(
            "the public headers are in `{}/`; cx's convention is `include/`, which dependents see (`{}` is only "
            "the package's own include directory now)",
            *public_include_, *public_include_));
    }

    // Executables: src/main.* and src/bin/ are found by convention; the others are [[bin]]s.
    const auto package = draft_.name ? package_name(*draft_.name) : std::nullopt;
    for (const auto& target : targets_) {
        if (target.library) {
            continue;
        }
        std::vector<path> code;
        std::ranges::copy_if(target.sources, std::back_inserter(code), [](const path& p) { return !is_header(p); });
        if (target.test) {
            for (const auto& source : code) {
                const auto rel = relative(source);
                if (!in(rel, "tests")) {
                    draft_.notes.push_back(std::format(
                        "{}: test `{}`: `{}` is not under tests/; cx builds each file in tests/ (or tests/<name>/ "
                        "with a main.*) as a test",
                        place(target), target.name, rel));
                    break;
                }
            }
            continue;
        }
        if (code.empty()) {
            draft_.notes.push_back(
                std::format("{}: executable `{}` has no sources cx could read", place(target), target.name));
            continue;
        }
        const auto main_it = std::ranges::find_if(code, [](const path& p) { return p.stem() == "main"; });
        const path main = main_it != code.end() ? *main_it : code.front();
        const auto rel = relative(main);
        const auto dir = std::filesystem::path{rel}.parent_path().generic_string();
        const bool conventional_main = dir == "src" && main.stem() == "main";
        if (conventional_main && package && *package == target.name) {
            continue;
        }
        if (conventional_main) {
            draft_.notes.push_back(std::format(
                "{}: `{}` builds src/{}, which cx builds as the binary named after the package (`{}`); rename the "
                "package or use `[[bin]]` with another file",
                place(target), target.name, main.filename().string(), package.value_or("?")));
            continue;
        }
        if ((dir == "src/bin" && main.stem() == target.name) ||
            (dir == "src/bin/" + target.name && main.stem() == "main")) {
            continue;
        }
        auto name = package_name(target.name);
        if (!name) {
            draft_.notes.push_back(
                std::format("{}: executable `{}` needs a name cx accepts", place(target), target.name));
            continue;
        }
        draft_.bins.push_back({.name = *name, .path = rel});
        // Without a main.*, only that file is the program; with one outside src/, its
        // whole directory is. Sources elsewhere outside src/ would be left out.
        const bool whole_dir = main.stem() == "main" && dir != "src";
        for (const auto& source : code) {
            const auto source_rel = relative(source);
            const auto source_dir = std::filesystem::path{source_rel}.parent_path().generic_string();
            if (source == main || in(source_rel, "src") || (whole_dir && in(source_dir, dir))) {
                continue;
            }
            draft_.notes.push_back(
                std::format("{}: `{}`, a source of `{}`, would not be built: put it next to `{}`{} or under src/",
                            place(target), source_rel, target.name, rel, whole_dir ? "" : " (renamed main.*)"));
        }
    }

    // Dependencies only test code links are dev-dependencies.
    std::set<std::size_t> linked_by_code;
    std::set<std::size_t> linked_by_tests;
    for (const auto& link : links_) {
        const auto* target = find_target(link.target);
        const bool test = link.test || (target != nullptr && target->test);
        (test ? linked_by_tests : linked_by_code).insert(link.dependency);
    }
    for (std::size_t i = 0; i < draft_.dependencies.size(); ++i) {
        auto& dep = draft_.dependencies[i];
        if (linked_by_tests.contains(i) && !linked_by_code.contains(i)) {
            dep.dev = true;
        }
        // set(SPDLOG_FMT_EXTERNAL ON CACHE ...) configures the dependency `spdlog`.
        if (dep.source == DependencyDraft::Source::Git || dep.source == DependencyDraft::Source::Path) {
            const auto prefix = upper(to_identifier(dep.name)) + "_";
            for (const auto& [variable, value] : cache_sets_) {
                if (variable.starts_with(prefix) && !value.empty() && !unresolved(value)) {
                    add_unique(dep.options, variable + "=" + value);
                }
            }
        }
        if (dep.targets.empty() && dep.source == DependencyDraft::Source::System) {
            if (const auto* known = known_package(dep.package)) {
                for (auto& target : split_spaces(known->targets)) {
                    dep.targets.push_back(std::move(target));
                }
            }
        }
    }
    if (!ignored_.empty()) {
        std::string list;
        for (const auto& name : ignored_) {
            list += (list.empty() ? "`" : ", `") + name + "`";
        }
        draft_.notes.push_back(std::format("other commands were not read: {}", list));
    }
}

// --- writing cx.toml --------------------------------------------------------------

std::string array(const std::vector<std::string>& items) {
    std::string out = "[";
    for (std::size_t i = 0; i < items.size(); ++i) {
        out += (i == 0 ? "" : ", ") + toml::quote(items[i]);
    }
    return out + "]";
}

std::string dependency_line(const DependencyDraft& dep) {
    std::vector<std::string> fields;
    using Source = DependencyDraft::Source;
    switch (dep.source) {
    case Source::Git:
        fields.push_back("git = " + toml::quote(dep.url));
        if (dep.tag) {
            fields.push_back("tag = " + toml::quote(*dep.tag));
        } else if (dep.rev) {
            fields.push_back("rev = " + toml::quote(*dep.rev));
        } else if (dep.branch) {
            fields.push_back("branch = " + toml::quote(*dep.branch));
        }
        break;
    case Source::Path: fields.push_back("path = " + toml::quote(dep.url)); break;
    case Source::System:
        fields.push_back(dep.pkg_config || dep.package.empty() || dep.package == dep.name
                             ? "system = true"
                             : "system = " + toml::quote(dep.package));
        if (dep.pkg_config) {
            fields.push_back("pkg-config = " + toml::quote(*dep.pkg_config));
        }
        if (dep.version) {
            fields.push_back("version = " + toml::quote(*dep.version));
        }
        break;
    case Source::Vcpkg:
        fields.push_back(dep.port.empty() || dep.port == dep.name ? "vcpkg = true"
                                                                  : "vcpkg = " + toml::quote(dep.port));
        if (!dep.package.empty() && dep.package != dep.name) {
            fields.push_back("package = " + toml::quote(dep.package));
        }
        break;
    }
    if (!dep.components.empty()) {
        fields.push_back("components = " + array(dep.components));
    }
    if (!dep.features.empty()) {
        fields.push_back("features = " + array(dep.features));
    }
    if (!dep.default_features) {
        fields.emplace_back("default-features = false");
    }
    if (!dep.targets.empty()) {
        fields.push_back("targets = " + array(dep.targets));
    }
    if (!dep.options.empty()) {
        fields.push_back("options = " + array(dep.options));
    }
    std::string out;
    for (const auto& comment : dep.comments) {
        out += "# " + comment + "\n";
    }
    out += toml::format_key(dep.name) + " = { ";
    for (std::size_t i = 0; i < fields.size(); ++i) {
        out += (i == 0 ? "" : ", ") + fields[i];
    }
    return out + " }\n";
}

} // namespace

Result<std::vector<CMakeCommand>> tokenize_cmake(std::string_view text) { return Tokenizer{text}.commands(); }

std::optional<std::string> vcpkg_platform(std::string_view expression) {
    auto inner = PlatformParser{expression}.parse();
    if (!inner) {
        return std::nullopt;
    }
    return std::format("cfg({})", *inner);
}

Result<Draft> from_cmake(const path& file, const path& package_dir) {
    Draft draft;
    CMakeScanner scanner{package_dir, draft};
    return scanner.scan(file, {}, false).transform([&] {
        scanner.finish();
        for (auto& dep : draft.dependencies) {
            if (dep.platform) {
                dep.platform = std::format("cfg({})", *dep.platform);
            }
        }
        return std::move(draft);
    });
}

Result<Draft> from_vcpkg(std::string_view json_text, std::string_view file) {
    auto document = json::parse(json_text);
    if (!document) {
        return std::unexpected(
            std::move(document).error().in_source(file, json_text).with_context(std::format("`{}`", file)));
    }
    if (document->as_object() == nullptr) {
        return fail("`{}`: expected a JSON object", file);
    }
    Draft draft;
    draft.sources.emplace_back(file);
    const auto note = [&](std::string what) { draft.notes.push_back(std::format("{}: {}", file, std::move(what))); };
    const auto string_member = [&](std::string_view key) -> std::optional<std::string> {
        const auto* value = document->find(key);
        if (value == nullptr || value->as_string() == nullptr) {
            return std::nullopt;
        }
        return *value->as_string();
    };
    draft.name = string_member("name");
    for (std::string_view key : {"version", "version-semver", "version-string", "version-date"}) {
        if (auto version = string_member(key)) {
            if (auto semver = semver_of(*version)) {
                draft.version = *semver;
            } else {
                note(std::format("`{}` \"{}\" is not a semver version; set `package.version`", key, *version));
            }
            break;
        }
    }
    if (const auto* description = document->find("description")) {
        if (const auto* text = description->as_string()) {
            draft.description = *text;
        } else if (const auto* lines = description->as_array(); lines != nullptr && !lines->empty()) {
            std::string joined;
            for (const auto& line : *lines) {
                if (const auto* part = line.as_string()) {
                    joined += (joined.empty() ? "" : " ") + *part;
                }
            }
            draft.description = joined;
        }
    }
    draft.license = string_member("license");
    for (std::string_view key : {"overrides", "builtin-baseline", "vcpkg-configuration", "supports"}) {
        if (document->find(key) != nullptr) {
            note(std::format("`{}` was not imported: cx installs ports with your vcpkg checkout's versions", key));
        }
    }
    const auto* dependencies = document->find("dependencies");
    if (dependencies == nullptr) {
        return draft;
    }
    if (dependencies->as_array() == nullptr) {
        return fail("`{}`: `dependencies` must be an array", file);
    }
    for (const auto& entry : *dependencies->as_array()) {
        DependencyDraft dep;
        dep.source = DependencyDraft::Source::Vcpkg;
        std::string port;
        if (const auto* text = entry.as_string()) {
            port = *text;
        } else if (entry.as_object() != nullptr) {
            const auto* name = entry.find("name");
            if (name == nullptr || name->as_string() == nullptr) {
                return fail("`{}`: a dependency object needs a `name`", file);
            }
            port = *name->as_string();
            if (const auto* host = entry.find("host"); host != nullptr && host->as_bool().value_or(false)) {
                note(std::format("`{}` is a host tool (`\"host\": true`); it was not imported. cx runs tools from "
                                 "`[build-dependencies]` or PATH",
                                 port));
                continue;
            }
            if (const auto* defaults = entry.find("default-features"); defaults != nullptr) {
                dep.default_features = defaults->as_bool().value_or(true);
            }
            if (const auto* features = entry.find("features"); features != nullptr && features->as_array()) {
                for (const auto& feature : *features->as_array()) {
                    if (const auto* feature_name = feature.as_string()) {
                        dep.features.push_back(*feature_name);
                    } else if (const auto* named = feature.find("name"); named != nullptr && named->as_string()) {
                        dep.features.push_back(*named->as_string());
                        if (feature.find("platform") != nullptr) {
                            note(std::format("feature `{}` of `{}` is platform-specific; cx enables it everywhere",
                                             *named->as_string(), port));
                        }
                    }
                }
            }
            if (const auto* minimum = entry.find("version>="); minimum != nullptr && minimum->as_string()) {
                dep.comments.push_back(
                    std::format("vcpkg.json asked for version>={}; cx installs the version of your vcpkg checkout",
                                *minimum->as_string()));
            }
            if (const auto* platform = entry.find("platform"); platform != nullptr && platform->as_string()) {
                dep.platform = vcpkg_platform(*platform->as_string());
                if (!dep.platform) {
                    note(std::format("`{}` is only for `{}`, which has no cx `cfg(...)`; it was not imported", port,
                                     *platform->as_string()));
                    continue;
                }
            }
        } else {
            return fail("`{}`: each dependency must be a string or an object", file);
        }
        auto name = package_name(port);
        if (!name) {
            note(std::format("port `{}` needs a dependency name cx accepts; it was not imported", port));
            continue;
        }
        dep.name = *name;
        dep.port = port;
        if (const auto* known = known_port(port)) {
            dep.package = std::string{known->package};
            dep.dev = known->test;
            for (auto& target : split_spaces(known->targets)) {
                dep.targets.push_back(std::move(target));
            }
        } else {
            dep.comments.push_back(
                std::format("TODO: check the find_package name (`package`) and `targets`; cx guesses `{}` and `{}::{}`",
                            port, port, port));
        }
        if (port.starts_with("boost-")) {
            dep.package = "Boost";
            dep.targets = {"Boost::" + port.substr(6)};
        }
        draft.dependencies.push_back(std::move(dep));
    }
    return draft;
}

Draft merge(std::vector<Draft> drafts) {
    Draft out;
    // CMake first: it knows the package and how the dependencies are linked.
    std::ranges::stable_partition(drafts, [](const Draft& d) {
        return std::ranges::none_of(
            d.dependencies, [](const DependencyDraft& dep) { return dep.source == DependencyDraft::Source::Vcpkg; });
    });
    for (auto& draft : drafts) {
        const auto take = [](auto& field, auto& value) {
            if (!field && value) {
                field = std::move(value);
            }
        };
        take(out.name, draft.name);
        take(out.version, draft.version);
        take(out.description, draft.description);
        take(out.license, draft.license);
        take(out.language, draft.language);
        take(out.standard, draft.standard);
        take(out.lib_kind, draft.lib_kind);
        const auto append = [](std::vector<std::string>& to, std::vector<std::string>& from) {
            for (auto& item : from) {
                add_unique(to, std::move(item));
            }
        };
        append(out.defines, draft.defines);
        append(out.flags, draft.flags);
        append(out.link_flags, draft.link_flags);
        append(out.link_libraries, draft.link_libraries);
        append(out.include_dirs, draft.include_dirs);
        append(out.notes, draft.notes);
        append(out.sources, draft.sources);
        for (auto& bin : draft.bins) {
            out.bins.push_back(std::move(bin));
        }
        for (auto& dep : draft.dependencies) {
            // A vcpkg port replaces the find_package() it provides, keeping how it's linked.
            if (dep.source == DependencyDraft::Source::Vcpkg) {
                const auto provides = [&](const DependencyDraft& existing) {
                    if (existing.source != DependencyDraft::Source::System) {
                        return false;
                    }
                    const auto package = normalized(existing.package.empty() ? existing.name : existing.package);
                    return package == normalized(dep.port) ||
                           (!dep.package.empty() && package == normalized(dep.package));
                };
                if (auto it = std::ranges::find_if(out.dependencies, provides); it != out.dependencies.end()) {
                    it->source = DependencyDraft::Source::Vcpkg;
                    it->port = dep.port;
                    if (it->package.empty()) {
                        it->package = dep.package;
                    }
                    it->features = dep.features;
                    it->default_features = dep.default_features;
                    it->version.reset(); // find_package's version came with the system copy
                    if (it->targets.empty()) {
                        it->targets = dep.targets;
                    }
                    if (!it->platform) {
                        it->platform = dep.platform;
                    }
                    for (auto& comment : dep.comments) {
                        if (!comment.starts_with("TODO")) {
                            it->comments.push_back(std::move(comment));
                        }
                    }
                    continue;
                }
            }
            if (std::ranges::contains(out.dependencies, dep.name, &DependencyDraft::name)) {
                continue;
            }
            out.dependencies.push_back(std::move(dep));
        }
    }
    return out;
}

std::string to_toml(const Draft& draft, std::string_view fallback_name, const std::optional<Author>& author) {
    std::string out;
    std::string from;
    for (const auto& source : draft.sources) {
        from += (from.empty() ? "" : ", ") + source;
    }
    out += std::format("# Imported from {} by `cx init --from`. Check the comments marked TODO and the\n"
                       "# notes at the end, then run `cx build`.\n",
                       from.empty() ? std::string{"an existing project"} : from);
    out += "[package]\n";
    const auto name = draft.name ? package_name(*draft.name) : std::nullopt;
    out += "name = " + toml::quote(name.value_or(std::string{fallback_name})) + "\n";
    out += "version = " + toml::quote(draft.version.value_or("0.1.0")) + "\n";
    if (draft.description && !draft.description->empty()) {
        out += "description = " + toml::quote(*draft.description) + "\n";
    }
    if (draft.license) {
        out += "license = " + toml::quote(*draft.license) + "\n";
    }
    if (author) {
        out += std::format("authors = [{}]\n", author_toml(*author));
    }
    const auto language = draft.language.value_or(Language::Cxx);
    out += std::format("language = \"{}\"\n", to_string(language));
    // Only standards cx knows; the language's default otherwise.
    constexpr std::array kCxx{98, 11, 14, 17, 20, 23, 26};
    constexpr std::array kC{90, 99, 11, 17, 23};
    int standard = language == Language::Cxx ? 23 : 17;
    if (draft.standard && (language == Language::Cxx ? std::ranges::contains(kCxx, *draft.standard)
                                                     : std::ranges::contains(kC, *draft.standard))) {
        standard = *draft.standard;
    }
    out += std::format("standard = {}\n", standard);

    // Dependencies, by section; each section sorted by name.
    std::map<std::pair<std::optional<std::string>, bool>, std::vector<const DependencyDraft*>> sections;
    for (const auto& dep : draft.dependencies) {
        sections[{dep.platform, dep.dev}].push_back(&dep);
    }
    if (!sections.contains({std::nullopt, false})) {
        sections[{std::nullopt, false}];
    }
    for (auto& [key, deps] : sections) {
        std::ranges::sort(deps, {}, &DependencyDraft::name);
        const auto& [platform, dev] = key;
        const std::string kind = dev ? "dev-dependencies" : "dependencies";
        out += platform ? std::format("\n[target.{}.{}]\n", toml::format_key(*platform), kind)
                        : std::format("\n[{}]\n", kind);
        for (const auto* dep : deps) {
            out += dependency_line(*dep);
        }
    }

    if (!draft.defines.empty() || !draft.flags.empty() || !draft.link_flags.empty() || !draft.link_libraries.empty() ||
        !draft.include_dirs.empty()) {
        out += "\n[build]\n";
        for (auto [key, list] : std::array<std::pair<std::string_view, const std::vector<std::string>*>, 5>{
                 {{"defines", &draft.defines},
                  {"flags", &draft.flags},
                  {"link-flags", &draft.link_flags},
                  {"link-libraries", &draft.link_libraries},
                  {"include-dirs", &draft.include_dirs}}}) {
            if (!list->empty()) {
                out += std::format("{} = {}\n", key, array(*list));
            }
        }
    }
    if (draft.lib_kind) {
        out += std::format("\n[lib]\nkind = {}\n", toml::quote(*draft.lib_kind));
    }
    for (const auto& bin : draft.bins) {
        out += std::format("\n[[bin]]\nname = {}\npath = {}\n", toml::quote(bin.name), toml::quote(bin.path));
    }
    if (!draft.notes.empty()) {
        out += "\n# Not imported (cx init --from printed these as well):\n";
        for (const auto& note : draft.notes) {
            // One comment line per note line.
            std::size_t start = 0;
            while (start <= note.size()) {
                const auto end = note.find('\n', start);
                out += "# - " + note.substr(start, end == std::string::npos ? std::string::npos : end - start) + "\n";
                if (end == std::string::npos) {
                    break;
                }
                start = end + 1;
            }
        }
    }
    return out;
}

} // namespace cx::importer

/**
 * @file toml.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief The TOML parser and writer helpers.
 */
#include "cx/formats/toml.hpp"

#include "cx/formats/limits.hpp"
#include "cx/support/fs.hpp"
#include "cx/support/number.hpp"
#include "cx/support/suggest.hpp"

#include <cctype>
#include <charconv>
#include <cstddef>
#include <initializer_list>
#include <limits>
#include <set>
#include <span>

namespace cx::toml {

const Value* Value::find(std::string_view key) const {
    if (!is_table()) {
        return nullptr;
    }
    const auto& table = as_table();
    if (auto it = table.find(key); it != table.end()) {
        return &it->second;
    }
    return nullptr;
}

std::string_view Value::type_name() const {
    switch (data_.index()) {
    case 0: return "string";
    case 1: return "integer";
    case 2: return "float";
    case 3: return "boolean";
    case 4: return "array";
    case 5: return "table";
    default: return "unknown";
    }
}

const Value* find(const Table& table, std::string_view key) {
    auto it = table.find(key);
    return it == table.end() ? nullptr : &it->second;
}

const Value* find_path(const Table& table, std::initializer_list<std::string_view> path) {
    const Table* current = &table;
    const Value* found = nullptr;
    for (const auto key : path) {
        if (current == nullptr) {
            return nullptr;
        }
        found = find(*current, key);
        if (found == nullptr) {
            return nullptr;
        }
        if (found->is_array() && !found->as_array().empty() && found->as_array().back().is_table()) {
            current = &found->as_array().back().as_table();
        } else {
            current = found->is_table() ? &found->as_table() : nullptr;
        }
    }
    return found;
}

namespace {

bool is_bare_char(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
}

void append_utf8(std::string& out, std::uint32_t cp) {
    if (cp < 0x80) {
        out += static_cast<char>(cp);
    } else if (cp < 0x800) {
        out += static_cast<char>(0xC0 | (cp >> 6));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        out += static_cast<char>(0xE0 | (cp >> 12));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | (cp >> 18));
        out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    }
}

Value to_value(std::string s) { return Value{std::move(s)}; }

class Parser {
public:
    Parser(std::string_view text, std::string_view source) : text_(text), source_(source) {}

    Result<Table> parse() {
        Table root;
        Table* current = &root;
        while (true) {
            skip_whitespace_and_newlines();
            if (eof()) {
                return root;
            }
            auto line = peek() == '['
                            ? parse_header(root).transform([&](Table* table) { current = table; })
                            : parse_key_value(*current);
            auto done = std::move(line).and_then([&] { return expect_line_end(); });
            if (!done) {
                return forward_error(done);
            }
        }
    }

private:
    std::string_view text_;
    std::string_view source_;
    std::size_t pos_ = 0;
    std::size_t line_ = 1;
    std::size_t line_start_ = 0;
    // How deep the value being parsed is nested: reading (and later destroying) it recurses.
    std::size_t depth_ = 0;
    // Tables created by an explicit [header] (to reject duplicate headers).
    std::set<const Table*> explicit_tables_;
    // Inline tables and static arrays may not be extended later. Tables and arrays
    // live in Box allocations, so these addresses stay valid when Values move.
    std::set<const void*> frozen_;

    // The key or table header being parsed, for errors about it.
    SourceSpan key_;

    /// An error at the current position. These messages are short enough to be the label too.
    [[nodiscard]] std::unexpected<Error> error(std::string_view message) const {
        const bool on_character = !eof() && peek() != '\n' && peek() != '\r';
        // The label is the message without its advice.
        return error_at({.offset = pos_, .length = on_character ? std::size_t{1} : 0},
                        std::string{message.substr(0, message.find("; "))}, message);
    }

    /// An error about a part of the current line.
    [[nodiscard]] std::unexpected<Error> error_at(SourceSpan span, std::string label, std::string_view message) const {
        return std::unexpected(
            Error{std::format("{}:{}:{}: {}", source_, line_, span.offset - line_start_ + 1, message)}.at(
                span, std::move(label)));
    }

    /// An error about `span`, solved by the edits. They are not for certain: cx guesses what was meant.
    [[nodiscard]] std::unexpected<Error> with_guess(std::unexpected<Error> failed, std::string message,
                                                    std::vector<std::pair<SourceSpan, std::string>> edits) const {
        return std::unexpected(std::move(failed).error().with_fix(
            {.message = std::move(message), .edits = std::move(edits), .certain = false}));
    }

    /// What a version requirement can start with.
    static constexpr std::string_view kOperators = "<>=^~";

    /// An error for text that starts at `start` and isn't a value: most often a string without its quotes.
    [[nodiscard]] std::unexpected<Error> not_a_value(std::size_t start, std::string_view label,
                                                     std::string_view what) const {
        // To the end of the line, or of the item in an array or inline table.
        const std::string_view ends = depth_ > 0 ? "\r\n#,]}" : "\r\n#";
        auto end = std::min(text_.find_first_of(ends, start), text_.size());
        // The bounds of a version range belong together: ">=1.2, <2".
        while (end < text_.size() && text_[end] == ',') {
            const auto next = text_.find_first_not_of(" \t", end + 1);
            if (next == std::string_view::npos || !kOperators.contains(text_[next])) {
                break;
            }
            end = std::min(text_.find_first_of(ends, next), text_.size());
        }
        while (end > start && (text_[end - 1] == ' ' || text_[end - 1] == '\t')) {
            --end;
        }
        const auto written = text_.substr(start, end - start);
        if (written.empty()) {
            return error("expected a value; write one, such as \"text\", 1, true or [\"a\", \"b\"]");
        }
        const SourceSpan span{.offset = start, .length = written.size()};
        std::string lower;
        for (const char c : written) {
            lower += c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
        }
        if (lower == "true" || lower == "false" || lower == "yes" || lower == "no") {
            const bool on = lower == "true" || lower == "yes";
            return with_guess(
                error_at(span, std::string{label}, std::format("{}; booleans are `true` and `false`", what)),
                "write the boolean", {{span, on ? "true" : "false"}});
        }
        auto failed = error_at(span, std::string{label}, std::format("{}; text needs quotes", what));
        // Something that has quotes already, or a list or table that was cut off, isn't that simple.
        return written.find_first_of(kOperators.contains(written.front()) ? "\"'\\[]{}" : "\"'\\[]{}=") !=
                       std::string_view::npos
                   ? failed
                   : with_guess(std::move(failed), "put it in quotes", {{span, quote(written)}});
    }

    /// An error about a string that isn't closed on its line.
    [[nodiscard]] std::unexpected<Error> unterminated(std::string_view message, std::string_view closing) const {
        auto end = pos_;
        while (end > 0 && (text_[end - 1] == ' ' || text_[end - 1] == '\t' || text_[end - 1] == '\r')) {
            --end;
        }
        return with_guess(error(message), "close the string", {{{.offset = end, .length = 0}, std::string{closing}}});
    }

    /// An error about two items without a comma between them.
    [[nodiscard]] std::unexpected<Error> missing_comma(std::string_view message) const {
        auto end = pos_;
        while (end > 0 && std::string_view{" \t\r\n"}.contains(text_[end - 1])) {
            --end;
        }
        // Only on one line: a comment may be in between otherwise.
        return eof() || peek() == '\n' || peek() == '\r' || end < line_start_
                   ? error(message)
                   : with_guess(error(message), "add a comma", {{{.offset = end, .length = 0}, ","}});
    }

    /// An error about a second definition, which also shows the first one.
    [[nodiscard]] std::unexpected<Error> error_again(const Value& first, std::string label,
                                                     std::string_view message) const {
        auto again = error_at(key_, std::move(label), message);
        return first.key_span().length == 0
                   ? again
                   : std::unexpected(std::move(again).error().also_at(first.key_span(), "first defined here"));
    }

    /// From `start` to the current position, without trailing whitespace.
    [[nodiscard]] SourceSpan span_from(std::size_t start) const {
        auto end = pos_;
        while (end > start && (text_[end - 1] == ' ' || text_[end - 1] == '\t')) {
            --end;
        }
        return {.offset = start, .length = end - start};
    }

    [[nodiscard]] bool eof() const { return pos_ >= text_.size(); }
    [[nodiscard]] char peek(std::size_t ahead = 0) const {
        return pos_ + ahead < text_.size() ? text_[pos_ + ahead] : '\0';
    }
    char advance() {
        const char c = text_[pos_++];
        if (c == '\n') {
            ++line_;
            line_start_ = pos_;
        }
        return c;
    }
    [[nodiscard]] bool starts_with(std::string_view s) const { return text_.substr(pos_).starts_with(s); }

    void skip_whitespace() {
        while (!eof() && (peek() == ' ' || peek() == '\t')) {
            advance();
        }
    }

    void skip_comment() {
        if (peek() == '#') {
            while (!eof() && peek() != '\n') {
                advance();
            }
        }
    }

    bool skip_newline() {
        if (peek() == '\n') {
            advance();
            return true;
        }
        if (peek() == '\r' && peek(1) == '\n') {
            advance();
            advance();
            return true;
        }
        return false;
    }

    void skip_whitespace_and_newlines() {
        while (!eof()) {
            skip_whitespace();
            skip_comment();
            if (!skip_newline()) {
                break;
            }
        }
    }

    Result<void> expect_line_end() {
        skip_whitespace();
        skip_comment();
        if (eof() || skip_newline()) {
            return {};
        }
        return error(std::format("expected newline, found '{}'; write every key on a line of its own", peek()));
    }

    // --- keys -------------------------------------------------------------

    Result<std::string> parse_simple_key() {
        if (peek() == '"') {
            return parse_basic_string();
        }
        if (peek() == '\'') {
            return parse_literal_string();
        }
        const std::size_t start = pos_;
        while (!eof() && is_bare_char(peek())) {
            advance();
        }
        if (start == pos_) {
            return error("expected a key");
        }
        if (peek() == '/') { // `acme/zlib = "1.0"`: a scoped package's name
            while (!eof() && (is_bare_char(peek()) || peek() == '/')) {
                advance();
            }
            const auto key = text_.substr(start, pos_ - start);
            return std::unexpected(
                error_at(span_from(start), "needs quotes",
                         std::format("a key with a `/` needs quotes; write \"{}\" in quotes", key))
                    .error()
                    .with_fix({.message = "put it in quotes", .edits = {{span_from(start), quote(key)}}}));
        }
        return std::string{text_.substr(start, pos_ - start)};
    }

    Result<std::vector<std::string>> parse_dotted_key() {
        std::vector<std::string> parts;
        while (true) {
            skip_whitespace();
            auto part = parse_simple_key();
            if (!part) {
                return forward_error(part);
            }
            parts.push_back(std::move(*part));
            if (parts.size() > archive::kMaxNesting) {
                return error(std::format("the key has more than {} parts", archive::kMaxNesting));
            }
            skip_whitespace();
            if (peek() != '.') {
                return parts;
            }
            advance();
        }
    }

    // --- tables -----------------------------------------------------------

    Result<Table*> descend(Table& table, const std::string& key, bool for_header) {
        auto it = table.find(key);
        if (it == table.end()) {
            it = table.emplace(key, Value{Table{}}).first;
            it->second.set_line(line_);
            it->second.set_span(key_);
        }
        Value& v = it->second;
        if (v.is_table()) {
            if (frozen_.contains(&v.as_table())) {
                return error_again(v, "can't add to an inline table",
                                   std::format("cannot extend inline table '{}'; add the key inside its braces", key));
            }
            return &v.as_table();
        }
        if (for_header && v.is_array() && !frozen_.contains(&v.as_array()) && !v.as_array().empty() &&
            v.as_array().back().is_table()) {
            return &v.as_array().back().as_table();
        }
        return error_again(v, "not a table", std::format("key '{}' is already defined as a {}", key, v.type_name()));
    }

    /// Walks all but the last key of a dotted path, creating tables as needed.
    Result<Table*> descend_path(Table& table, std::span<const std::string> path, bool for_header) {
        Result<Table*> current = &table;
        for (const auto& key : path.first(path.size() - 1)) {
            current = current.and_then([&](Table* t) { return descend(*t, key, for_header); });
        }
        return current;
    }

    Result<void> expect_char(char c, std::string_view message) {
        if (peek() != c) {
            return error(message);
        }
        advance();
        return {};
    }

    Result<Table*> parse_header(Table& root) {
        const auto start = pos_;
        advance(); // '['
        const bool array_of_tables = peek() == '[';
        if (array_of_tables) {
            advance();
        }
        return parse_dotted_key().and_then([&](std::vector<std::string> path) -> Result<Table*> {
            skip_whitespace();
            auto closed = expect_char(']', "expected ']' to close table header").and_then([&]() -> Result<void> {
                return array_of_tables ? expect_char(']', "expected ']]' to close array-of-tables header")
                                       : Result<void>{};
            });
            if (!closed) {
                return forward_error(closed);
            }
            key_ = span_from(start);
            return descend_path(root, path, true).and_then([&](Table* parent) {
                return array_of_tables ? append_table(*parent, path.back()) : open_table(*parent, path.back());
            });
        });
    }

    Result<Table*> append_table(Table& parent, const std::string& key) {
        auto it = parent.find(key);
        if (it == parent.end()) {
            it = parent.emplace(key, Value{Array{}}).first;
            it->second.set_span(key_);
        }
        if (!it->second.is_array() || frozen_.contains(&it->second.as_array())) {
            return error_again(
                it->second, "not an array of tables",
                std::format("key '{0}' is not an array of tables; use another name, or write every one as `[[{0}]]`",
                            key));
        }
        auto& array = it->second.as_array();
        array.emplace_back(Table{});
        array.back().set_line(line_);
        array.back().set_span(key_);
        return &array.back().as_table();
    }

    Result<Table*> open_table(Table& parent, const std::string& key) {
        if (auto it = parent.find(key); it != parent.end() && it->second.is_table()) {
            Table* existing = &it->second.as_table();
            if (explicit_tables_.contains(existing) || frozen_.contains(existing)) {
                return error_again(
                    it->second, "defined again",
                    std::format("table '{}' is defined more than once; move the keys into one of them", key));
            }
            explicit_tables_.insert(existing);
            it->second.set_span(key_); // its own header, rather than the subtable's that came first
            return existing;
        }
        return descend(parent, key, true).transform([&](Table* table) {
            explicit_tables_.insert(table);
            return table;
        });
    }

    Result<void> parse_key_value(Table& table) {
        const auto key_line = line_;
        const auto key_start = pos_;
        return parse_dotted_key().and_then([&](std::vector<std::string> path) -> Result<void> {
            key_ = span_from(key_start);
            const auto key = key_; // a nested table changes it
            skip_whitespace();
            auto target = expect_char('=', "expected '=' after key; write `key = value`").and_then([&] {
                skip_whitespace();
                return descend_path(table, path, false);
            });
            return std::move(target).and_then([&, key](Table* t) -> Result<void> {
                if (const auto first = t->find(path.back()); first != t->end()) {
                    return error_again(first->second, "defined again",
                                       std::format("duplicate key '{}'; remove one of them", path.back()));
                }
                // Each part of a dotted key is a table of its own.
                depth_ += path.size() - 1;
                auto parsed = parse_value();
                depth_ -= path.size() - 1;
                return std::move(parsed).transform([&](Value value) {
                    value.set_line(key_line);
                    value.set_key_span(key);
                    auto [it, _] = t->emplace(path.back(), std::move(value));
                    freeze_inline(it->second);
                });
            });
        });
    }

    // Values defined inline (inline tables, arrays) are immutable after definition.
    void freeze_inline(Value& v) {
        if (v.is_table()) {
            frozen_.insert(&v.as_table());
            for (auto& [_, child] : v.as_table()) {
                freeze_inline(child);
            }
        } else if (v.is_array()) {
            frozen_.insert(&v.as_array());
            for (auto& child : v.as_array()) {
                freeze_inline(child);
            }
        }
    }

    // --- values -----------------------------------------------------------

    /// Parses an array or inline table, one level deeper.
    template <typename F>
    Result<Value> nested(F parse) {
        if (depth_ >= archive::kMaxNesting) {
            return error(std::format("arrays and tables are nested more than {} levels deep", archive::kMaxNesting));
        }
        ++depth_;
        auto value = parse();
        --depth_;
        return value;
    }

    Result<Value> parse_value() {
        const auto start = pos_;
        return parse_any_value().transform([&](Value value) {
            value.set_span({.offset = start, .length = pos_ - start});
            return value;
        });
    }

    Result<Value> parse_any_value() {
        const char c = peek();
        if (c == '"') {
            return parse_basic_string().transform(to_value);
        }
        if (c == '\'') {
            return parse_literal_string().transform(to_value);
        }
        if (c == '[') {
            return nested([&] { return parse_array(); });
        }
        if (c == '{') {
            return nested([&] { return parse_inline_table(); });
        }
        if (starts_with("true")) {
            pos_ += 4;
            return Value{true};
        }
        if (starts_with("false")) {
            pos_ += 5;
            return Value{false};
        }
        return parse_number();
    }

    Result<Value> parse_array() {
        advance(); // '['
        Array array;
        while (true) {
            skip_whitespace_and_newlines();
            if (peek() == ']') {
                advance();
                return Value{std::move(array)};
            }
            auto item = parse_value();
            if (!item) {
                return forward_error(item);
            }
            array.push_back(std::move(*item));
            skip_whitespace_and_newlines();
            if (peek() == ',') {
                advance();
            } else if (peek() == ']') {
                advance();
                return Value{std::move(array)};
            } else {
                return missing_comma("expected ',' or ']' in array; separate the values with commas, and end with `]`");
            }
        }
    }

    Result<Value> parse_inline_table() {
        advance(); // '{'
        Table table;
        skip_whitespace();
        if (peek() == '}') {
            advance();
            return Value{std::move(table)};
        }
        while (true) {
            skip_whitespace();
            auto entry = parse_key_value(table);
            if (!entry) {
                return forward_error(entry);
            }
            skip_whitespace();
            if (peek() == ',') {
                advance();
            } else if (peek() == '}') {
                advance();
                return Value{std::move(table)};
            } else {
                return missing_comma("expected ',' or '}' in inline table; separate the keys with commas, and end with "
                                     "`}` on the same line");
            }
        }
    }

    Result<Value> parse_number() {
        const std::size_t start = pos_;
        while (!eof() && (is_bare_char(peek()) || peek() == '+' || peek() == '.')) {
            advance();
        }
        std::string token;
        for (char c : text_.substr(start, pos_ - start)) {
            if (c != '_') {
                token += c;
            }
        }
        if (token.empty()) {
            return not_a_value(start, "not a TOML value", "expected a value");
        }
        if (token == "inf" || token == "+inf") {
            return Value{std::numeric_limits<double>::infinity()};
        }
        if (token == "-inf") {
            return Value{-std::numeric_limits<double>::infinity()};
        }
        if (token == "nan" || token == "+nan" || token == "-nan") {
            return Value{std::numeric_limits<double>::quiet_NaN()};
        }

        std::string_view digits = token;
        bool negative = false;
        if (digits.front() == '+' || digits.front() == '-') {
            negative = digits.front() == '-';
            digits.remove_prefix(1);
            // std::from_chars takes a sign of its own.
            if (digits.empty() || digits.front() == '+' || digits.front() == '-') {
                return not_a_value(start, "not a TOML value", std::format("invalid value '{}'", token));
            }
        }
        int base = 10;
        if (digits.size() > 2 && digits[0] == '0') {
            switch (digits[1]) {
            case 'x': base = 16; break;
            case 'o': base = 8; break;
            case 'b': base = 2; break;
            default: break;
            }
            if (base != 10) {
                digits.remove_prefix(2);
            }
        }
        if (base == 10 && digits.find_first_of(".eE") != std::string_view::npos) {
            const auto d = number::parse_double(digits);
            if (!d) {
                // "hello" isn't a mistyped number, only taken for one because of its "e".
                const bool word = std::isalpha(static_cast<unsigned char>(token.front())) != 0;
                return word ? not_a_value(start, "not a TOML value", std::format("invalid value '{}'", token))
                            : not_a_value(start, "not a number", std::format("invalid float '{}'", token));
            }
            return Value{negative ? -*d : *d};
        }
        // Unsigned: the lowest integer's magnitude doesn't fit a signed one, and `0x-5` is no number.
        std::uint64_t magnitude = 0;
        auto [ptr, ec] = std::from_chars(digits.data(), digits.data() + digits.size(), magnitude, base);
        const auto highest = static_cast<std::uint64_t>(INT64_MAX) + (negative ? 1 : 0);
        if (ec != std::errc{} || ptr != digits.data() + digits.size() || magnitude > highest) {
            return not_a_value(start, "not a TOML value", std::format("invalid value '{}'", token));
        }
        return Value{static_cast<std::int64_t>(negative ? 0 - magnitude : magnitude)};
    }

    Result<std::uint32_t> parse_hex(int count) {
        std::uint32_t cp = 0;
        for (int i = 0; i < count; ++i) {
            if (eof()) {
                return error("unterminated unicode escape");
            }
            const char c = advance();
            cp <<= 4;
            if (c >= '0' && c <= '9') {
                cp |= static_cast<std::uint32_t>(c - '0');
            } else if (c >= 'a' && c <= 'f') {
                cp |= static_cast<std::uint32_t>(c - 'a' + 10);
            } else if (c >= 'A' && c <= 'F') {
                cp |= static_cast<std::uint32_t>(c - 'A' + 10);
            } else {
                return error("invalid unicode escape");
            }
        }
        return cp;
    }

    Result<void> parse_escape(std::string& out) {
        advance(); // backslash
        if (eof()) {
            return error("unterminated escape sequence");
        }
        const auto push = [&](char c) -> Result<void> {
            out += c;
            return {};
        };
        const auto push_codepoint = [&](std::uint32_t cp) { append_utf8(out, cp); };
        const char c = advance();
        switch (c) {
        case 'b': return push('\b');
        case 't': return push('\t');
        case 'n': return push('\n');
        case 'f': return push('\f');
        case 'r': return push('\r');
        case 'e': return push('\x1b');
        case '"': return push('"');
        case '\\': return push('\\');
        case 'u': return parse_hex(4).transform(push_codepoint);
        case 'U': return parse_hex(8).transform(push_codepoint);
        default:
            return error(
                std::format("invalid escape sequence '\\{}'; write `\\\\` for a backslash, or use single quotes", c));
        }
    }

    Result<std::string> parse_basic_string() {
        if (starts_with(R"(""")")) {
            return parse_multiline_basic_string();
        }
        advance(); // '"'
        std::string out;
        while (true) {
            if (eof() || peek() == '\n') {
                return unterminated("unterminated string; end it with `\"`, on the same line", "\"");
            }
            if (peek() == '"') {
                advance();
                return out;
            }
            if (peek() == '\\') {
                if (auto escaped = parse_escape(out); !escaped) {
                    return forward_error(escaped);
                }
            } else {
                out += advance();
            }
        }
    }

    Result<std::string> parse_multiline_basic_string() {
        pos_ += 3;
        skip_newline(); // a newline right after the opening quotes is trimmed
        std::string out;
        while (true) {
            if (eof()) {
                return error("unterminated multi-line string");
            }
            if (starts_with(R"(""")")) {
                pos_ += 3;
                // Up to two additional quotes belong to the content.
                for (int i = 0; i < 2 && peek() == '"'; ++i) {
                    out += advance();
                }
                return out;
            }
            if (peek() != '\\') {
                out += advance();
                continue;
            }
            // A line-ending backslash trims all following whitespace and newlines.
            std::size_t look = pos_ + 1;
            while (look < text_.size() && (text_[look] == ' ' || text_[look] == '\t')) {
                ++look;
            }
            if (look < text_.size() && (text_[look] == '\n' || text_[look] == '\r')) {
                advance();
                while (!eof() && (peek() == ' ' || peek() == '\t' || peek() == '\n' || peek() == '\r')) {
                    advance();
                }
            } else if (auto escaped = parse_escape(out); !escaped) {
                return forward_error(escaped);
            }
        }
    }

    Result<std::string> parse_literal_string() {
        if (starts_with("'''")) {
            pos_ += 3;
            skip_newline();
            std::string out;
            while (true) {
                if (eof()) {
                    return error("unterminated multi-line literal string");
                }
                if (starts_with("'''")) {
                    pos_ += 3;
                    for (int i = 0; i < 2 && peek() == '\''; ++i) {
                        out += advance();
                    }
                    return out;
                }
                out += advance();
            }
        }
        advance(); // '\''
        std::string out;
        while (true) {
            if (eof() || peek() == '\n') {
                return unterminated("unterminated literal string; end it with `'`, on the same line", "'");
            }
            const char c = advance();
            if (c == '\'') {
                return out;
            }
            out += c;
        }
    }
};

} // namespace

std::optional<ErrorFix> surround(const Value& value, std::string before, std::string after, std::string message) {
    const auto span = value.span();
    if (span.length == 0) {
        return std::nullopt;
    }
    return ErrorFix{.message = std::move(message),
                    .edits = {{{.offset = span.offset, .length = 0}, std::move(before)},
                              {{.offset = span.offset + span.length, .length = 0}, std::move(after)}}};
}

std::optional<ErrorFix> double_brackets(const Value& value) {
    // Only a table with a header has no key of its own.
    const bool header = value.is_table() && value.key_span().offset == value.span().offset;
    return header ? surround(value, "[", "]", "write it with two brackets, as there can be several") : std::nullopt;
}

std::optional<ErrorFix> did_you_mean(const Value& value, std::span<const std::string> known) {
    if (!value.is_string() || value.span().length == 0) {
        return std::nullopt;
    }
    const auto closest = suggest(value.as_string(), known);
    if (!closest) {
        return std::nullopt;
    }
    return ErrorFix{.message = std::format("did you mean `{}`?", *closest),
                    .edits = {{value.span(), quote(*closest)}},
                    .certain = false};
}

std::function<Error(Error)> one_of(const Value& value, const std::vector<std::string>& known) {
    std::string label = "expected ";
    for (std::size_t i = 0; i < known.size(); ++i) {
        label += i == 0 ? "" : i + 1 == known.size() ? " or " : ", ";
        label += quote(known[i]);
    }
    return [place = located(value, std::move(label)), fix = with_fix(did_you_mean(value, known))](Error error) {
        return fix(place(std::move(error)));
    };
}

Result<Table> parse(std::string_view text, std::string_view source_name) {
    return Parser{text, source_name}.parse();
}

Result<Table> parse_file(const std::filesystem::path& path) {
    return fs::read_file(path).and_then([&](const std::string& text) { return parse(text, path.string()); });
}

std::string quote(std::string_view s) {
    std::string out = "\"";
    for (char c : s) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\t': out += "\\t"; break;
        case '\r': out += "\\r"; break;
        default:
            if (static_cast<unsigned char>(c) < 0x20) {
                out += std::format("\\u{:04X}", static_cast<unsigned>(c));
            } else {
                out += c;
            }
        }
    }
    out += '"';
    return out;
}

bool is_bare_key(std::string_view key) {
    if (key.empty()) {
        return false;
    }
    for (char c : key) {
        if (!is_bare_char(c)) {
            return false;
        }
    }
    return true;
}

std::string format_key(std::string_view key) {
    return is_bare_key(key) ? std::string{key} : quote(key);
}

} // namespace cx::toml

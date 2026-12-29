/**
 * @file json.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief The JSON writer and reader.
 */
#include "cx/formats/json.hpp"

#include "cx/support/number.hpp"

#include <charconv>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

namespace cx::json {

std::string quote(std::string_view text) {
    std::string out = "\"";
    for (char c : text) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (static_cast<unsigned char>(c) < 0x20) {
                out += std::format("\\u{:04x}", static_cast<unsigned>(static_cast<unsigned char>(c)));
            } else {
                out += c;
            }
        }
    }
    out += '"';
    return out;
}

std::string Value::dump() const {
    struct Visitor {
        std::string operator()(std::nullptr_t) const { return "null"; }
        std::string operator()(bool v) const { return v ? "true" : "false"; }
        std::string operator()(std::int64_t v) const { return std::to_string(v); }
        std::string operator()(double v) const { return std::format("{}", v); }
        std::string operator()(const std::string& v) const { return quote(v); }
        std::string operator()(const Array& v) const {
            std::string out = "[";
            for (std::size_t i = 0; i < v.size(); ++i) {
                out += (i == 0 ? "" : ",") + v[i].dump();
            }
            return out + "]";
        }
        std::string operator()(const Object& v) const {
            std::string out = "{";
            for (std::size_t i = 0; i < v.size(); ++i) {
                out += (i == 0 ? "" : ",") + quote(v[i].first) + ":" + v[i].second.dump();
            }
            return out + "}";
        }
    };
    return std::visit(Visitor{}, data_);
}

std::string Value::pretty(int indent) const {
    const auto pad = [](int n) { return std::string(static_cast<std::size_t>(n), ' '); };
    if (const auto* array = as_array(); array != nullptr && !array->empty()) {
        std::string out = "[\n";
        for (std::size_t i = 0; i < array->size(); ++i) {
            out += pad(indent + 2) + (*array)[i].pretty(indent + 2) + (i + 1 < array->size() ? ",\n" : "\n");
        }
        return out + pad(indent) + "]";
    }
    if (const auto* object = as_object(); object != nullptr && !object->empty()) {
        std::string out = "{\n";
        for (std::size_t i = 0; i < object->size(); ++i) {
            out += pad(indent + 2) + quote((*object)[i].first) + ": " + (*object)[i].second.pretty(indent + 2) +
                   (i + 1 < object->size() ? ",\n" : "\n");
        }
        return out + pad(indent) + "}";
    }
    return dump();
}

Value& Value::set(std::string key, Value value) {
    if (auto* object = std::get_if<Object>(&data_)) {
        object->emplace_back(std::move(key), std::move(value));
    }
    return *this;
}

std::optional<bool> Value::as_bool() const {
    if (const auto* b = std::get_if<bool>(&data_)) {
        return *b;
    }
    return std::nullopt;
}

std::optional<std::int64_t> Value::as_integer() const {
    if (const auto* i = std::get_if<std::int64_t>(&data_)) {
        return *i;
    }
    if (const auto* d = std::get_if<double>(&data_);
        d != nullptr && *d >= -9.0e18 && *d <= 9.0e18 && static_cast<double>(static_cast<std::int64_t>(*d)) == *d) {
        return static_cast<std::int64_t>(*d);
    }
    return std::nullopt;
}

std::optional<double> Value::as_number() const {
    if (const auto* i = std::get_if<std::int64_t>(&data_)) {
        return static_cast<double>(*i);
    }
    if (const auto* d = std::get_if<double>(&data_)) {
        return *d;
    }
    return std::nullopt;
}

const Value* Value::find(std::string_view key) const {
    const auto* object = as_object();
    if (object == nullptr) {
        return nullptr;
    }
    const Value* found = nullptr;
    for (const auto& [name, value] : *object) {
        if (name == key) {
            found = &value;
        }
    }
    return found;
}

namespace {

class Parser {
public:
    explicit Parser(std::string_view text) : text_(text) {}

    Result<Value> document() {
        auto value = parse_value(0);
        if (!value) {
            return value;
        }
        space();
        if (pos_ != text_.size()) {
            return error("unexpected text after the JSON value");
        }
        return value;
    }

private:
    // Deep enough for any real file, shallow enough that recursion can't exhaust the stack.
    static constexpr int kMaxDepth = 256;

    std::string_view text_;
    std::size_t pos_ = 0;

    [[nodiscard]] Result<Value> error(std::string_view what) const {
        std::size_t line = 1;
        std::size_t column = 1;
        for (std::size_t i = 0; i < pos_ && i < text_.size(); ++i) {
            if (text_[i] == '\n') {
                ++line;
                column = 1;
            } else {
                ++column;
            }
        }
        return std::unexpected(Error{std::format("invalid JSON at line {}, column {}: {}", line, column, what)}.at(
            {.offset = pos_, .length = pos_ < text_.size() && text_[pos_] != '\n' ? std::size_t{1} : 0},
            std::string{what}));
    }

    void space() {
        while (pos_ < text_.size() &&
               (text_[pos_] == ' ' || text_[pos_] == '\t' || text_[pos_] == '\n' || text_[pos_] == '\r')) {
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

    bool literal(std::string_view word) {
        if (text_.substr(pos_).starts_with(word)) {
            pos_ += word.size();
            return true;
        }
        return false;
    }

    Result<Value> parse_value(int depth) {
        if (depth > kMaxDepth) {
            return error(std::format("arrays and objects are nested more than {} levels deep", kMaxDepth));
        }
        space();
        if (pos_ >= text_.size()) {
            return error("unexpected end of input");
        }
        const char c = text_[pos_];
        if (c == '{') {
            return object(depth);
        }
        if (c == '[') {
            return array(depth);
        }
        if (c == '"') {
            return string().transform([](std::string s) { return Value{std::move(s)}; });
        }
        if (literal("true")) {
            return Value{true};
        }
        if (literal("false")) {
            return Value{false};
        }
        if (literal("null")) {
            return Value{nullptr};
        }
        if (c == '-' || (c >= '0' && c <= '9')) {
            return number();
        }
        return error(std::format("unexpected character `{}`", c));
    }

    Result<Value> object(int depth) {
        ++pos_; // {
        Value out = Object{};
        if (consume('}')) {
            return out;
        }
        do {
            space();
            if (pos_ >= text_.size() || text_[pos_] != '"') {
                return error("expected a member name in quotes");
            }
            auto key = string();
            if (!key) {
                return std::unexpected(key.error());
            }
            if (!consume(':')) {
                return error("expected `:` after a member name");
            }
            auto value = parse_value(depth + 1);
            if (!value) {
                return value;
            }
            out.set(std::move(*key), std::move(*value));
        } while (consume(','));
        if (!consume('}')) {
            return error("expected `,` or `}`");
        }
        return out;
    }

    Result<Value> array(int depth) {
        ++pos_; // [
        Array out;
        if (consume(']')) {
            return Value{std::move(out)};
        }
        do {
            auto value = parse_value(depth + 1);
            if (!value) {
                return value;
            }
            out.push_back(std::move(*value));
        } while (consume(','));
        if (!consume(']')) {
            return error("expected `,` or `]`");
        }
        return Value{std::move(out)};
    }

    Result<Value> number() {
        const auto start = pos_;
        if (text_[pos_] == '-') {
            ++pos_;
        }
        const auto digits = [&] {
            const auto from = pos_;
            while (pos_ < text_.size() && text_[pos_] >= '0' && text_[pos_] <= '9') {
                ++pos_;
            }
            return pos_ > from;
        };
        if (!digits()) {
            return error("expected digits");
        }
        bool integral = true;
        if (pos_ < text_.size() && text_[pos_] == '.') {
            ++pos_;
            integral = false;
            if (!digits()) {
                return error("expected digits after `.`");
            }
        }
        if (pos_ < text_.size() && (text_[pos_] == 'e' || text_[pos_] == 'E')) {
            ++pos_;
            integral = false;
            if (pos_ < text_.size() && (text_[pos_] == '+' || text_[pos_] == '-')) {
                ++pos_;
            }
            if (!digits()) {
                return error("expected digits in the exponent");
            }
        }
        const std::string token{text_.substr(start, pos_ - start)};
        if (integral) {
            std::int64_t v = 0;
            const auto [end, ec] = std::from_chars(token.data(), token.data() + token.size(), v);
            if (ec == std::errc{} && end == token.data() + token.size()) {
                return Value{v};
            }
        }
        const auto d = number::parse_double(token);
        if (!d) {
            return error(std::format("number `{}` is out of range", token));
        }
        return Value{*d};
    }

    std::optional<unsigned> hex4() {
        if (pos_ + 4 > text_.size()) {
            return std::nullopt;
        }
        unsigned code = 0;
        for (int i = 0; i < 4; ++i) {
            const char c = text_[pos_++];
            code *= 16;
            if (c >= '0' && c <= '9') {
                code += static_cast<unsigned>(c - '0');
            } else if (c >= 'a' && c <= 'f') {
                code += static_cast<unsigned>(c - 'a' + 10);
            } else if (c >= 'A' && c <= 'F') {
                code += static_cast<unsigned>(c - 'A' + 10);
            } else {
                return std::nullopt;
            }
        }
        return code;
    }

    static void append_utf8(std::string& out, unsigned code) {
        if (code < 0x80) {
            out += static_cast<char>(code);
        } else if (code < 0x800) {
            out += static_cast<char>(0xC0 | (code >> 6));
            out += static_cast<char>(0x80 | (code & 0x3F));
        } else if (code < 0x10000) {
            out += static_cast<char>(0xE0 | (code >> 12));
            out += static_cast<char>(0x80 | ((code >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (code & 0x3F));
        } else {
            out += static_cast<char>(0xF0 | (code >> 18));
            out += static_cast<char>(0x80 | ((code >> 12) & 0x3F));
            out += static_cast<char>(0x80 | ((code >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (code & 0x3F));
        }
    }

    Result<std::string> string() {
        ++pos_; // "
        std::string out;
        while (pos_ < text_.size() && text_[pos_] != '"') {
            const char c = text_[pos_++];
            if (static_cast<unsigned char>(c) < 0x20) {
                --pos_;
                return std::unexpected(error("control character in a string").error());
            }
            if (c != '\\') {
                out += c;
                continue;
            }
            if (pos_ >= text_.size()) {
                break;
            }
            switch (text_[pos_++]) {
            case '"': out += '"'; break;
            case '\\': out += '\\'; break;
            case '/': out += '/'; break;
            case 'b': out += '\b'; break;
            case 'f': out += '\f'; break;
            case 'n': out += '\n'; break;
            case 'r': out += '\r'; break;
            case 't': out += '\t'; break;
            case 'u': {
                auto code = hex4();
                if (!code) {
                    return std::unexpected(error("expected four hex digits after `\\u`").error());
                }
                // A surrogate pair is one code point.
                if (*code >= 0xD800 && *code < 0xDC00 && text_.substr(pos_).starts_with("\\u")) {
                    pos_ += 2;
                    const auto low = hex4();
                    if (!low || *low < 0xDC00 || *low >= 0xE000) {
                        return std::unexpected(error("invalid surrogate pair").error());
                    }
                    *code = 0x10000 + ((*code - 0xD800) << 10) + (*low - 0xDC00);
                }
                append_utf8(out, *code);
                break;
            }
            default: --pos_; return std::unexpected(error("unknown escape sequence").error());
            }
        }
        if (pos_ >= text_.size()) {
            return std::unexpected(error("unterminated string").error());
        }
        ++pos_; // "
        return out;
    }
};

} // namespace

Result<Value> parse(std::string_view text) { return Parser{text}.document(); }

Value strings(const std::vector<std::string>& items) {
    Array out;
    for (const auto& item : items) {
        out.emplace_back(item);
    }
    return out;
}

Value from_toml(const toml::Table& table) {
    Object out;
    for (const auto& [key, value] : table) {
        out.emplace_back(key, from_toml(value));
    }
    return out;
}

Value from_toml(const toml::Value& value) {
    if (value.is_string()) {
        return value.as_string();
    }
    if (value.is_integer()) {
        return value.as_integer();
    }
    if (value.is_float()) {
        return value.as_float();
    }
    if (value.is_bool()) {
        return value.as_bool();
    }
    if (value.is_array()) {
        Array out;
        for (const auto& item : value.as_array()) {
            out.push_back(from_toml(item));
        }
        return out;
    }
    return from_toml(value.as_table());
}

} // namespace cx::json

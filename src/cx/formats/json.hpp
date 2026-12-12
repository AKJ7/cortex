/**
 * @file json.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief A small JSON writer and reader.
 *
 * Minimal JSON: the writer for `--message-format json` and `cx metadata` (roadmap 14),
 * and a reader for files cx imports (`cx init --from vcpkg.json`, roadmap 28). Objects
 * keep their insertion order, so output is deterministic.
 */
#pragma once

#include "cx/formats/toml.hpp"
#include "cx/support/error.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace cx::json {

class Value;
using Array = std::vector<Value>;
using Object = std::vector<std::pair<std::string, Value>>;

class Value {
public:
    Value() : data_(nullptr) {}
    Value(std::nullptr_t) : data_(nullptr) {}
    Value(bool v) : data_(v) {}
    Value(int v) : data_(static_cast<std::int64_t>(v)) {}
    Value(std::int64_t v) : data_(v) {}
    Value(double v) : data_(v) {}
    Value(std::size_t v) : data_(static_cast<std::int64_t>(v)) {}
    Value(const char* v) : data_(std::string{v}) {}
    Value(std::string v) : data_(std::move(v)) {}
    Value(std::string_view v) : data_(std::string{v}) {}
    Value(Array v) : data_(std::move(v)) {}
    Value(Object v) : data_(std::move(v)) {}

    /// Compact JSON on one line.
    [[nodiscard]] std::string dump() const;

    /**
     * @brief JSON over several lines, each nesting level indented by two spaces.
     *
     * @param indent The indentation of the line the value starts on
     * @return The text, without a final newline
     */
    [[nodiscard]] std::string pretty(int indent = 0) const;

    /// For objects: appends a member (keys are not checked for duplicates).
    Value& set(std::string key, Value value);

    [[nodiscard]] bool is_null() const { return std::holds_alternative<std::nullptr_t>(data_); }
    /// The value if it has that type, else nullptr (or nothing).
    [[nodiscard]] const std::string* as_string() const { return std::get_if<std::string>(&data_); }
    [[nodiscard]] const Array* as_array() const { return std::get_if<Array>(&data_); }
    [[nodiscard]] const Object* as_object() const { return std::get_if<Object>(&data_); }
    [[nodiscard]] std::optional<bool> as_bool() const;
    /** @brief The value as an integer: an integer, or a number without a fraction; else nullopt. */
    [[nodiscard]] std::optional<std::int64_t> as_integer() const;
    /** @brief The value as a floating-point number: any number; else nullopt. */
    [[nodiscard]] std::optional<double> as_number() const;
    /// For objects: the last member named `key` (as JSON parsers usually do), or nullptr.
    [[nodiscard]] const Value* find(std::string_view key) const;

private:
    std::variant<std::nullptr_t, bool, std::int64_t, double, std::string, Array, Object> data_;
};

/// Parses a JSON document (RFC 8259). Errors name the line and column.
Result<Value> parse(std::string_view text);

/// `text` as a JSON string literal, with quotes. Invalid UTF-8 is passed through.
std::string quote(std::string_view text);

/// An array of strings.
Value strings(const std::vector<std::string>& items);

/**
 * @brief The JSON form of a TOML value: tables become objects (keys sorted), arrays arrays.
 *
 * cx's TOML subset has no dates, so every value has a JSON form (roadmap 69).
 *
 * @param value The TOML value
 * @return The JSON value
 */
Value from_toml(const toml::Value& value);

/**
 * @brief The JSON object for a TOML table, as `from_toml` makes it.
 *
 * @param table The TOML table
 * @return The JSON object
 */
Value from_toml(const toml::Table& table);

} // namespace cx::json

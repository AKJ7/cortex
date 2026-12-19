/**
 * @file toml.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief A small TOML reader covering the subset cx needs for cx.toml and cx.lock.
 *
 * Tables, dotted keys, arrays of tables, basic/literal (multi-line) strings, integers,
 * floats, booleans, arrays and inline tables. Dates are not supported. Parsed values
 * remember the line of their key, for messages that point into a file.
 */
#pragma once

#include "cx/support/error.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <initializer_list>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace cx::toml {

class Value;
using Table = std::map<std::string, Value, std::less<>>;
using Array = std::vector<Value>;

/// Deep-copying owning pointer. Keeps tables/arrays at a stable address even when the
/// Value holding them is moved (e.g. by vector reallocation).
template <typename T>
class Box {
public:
    Box(T value) : ptr_(std::make_unique<T>(std::move(value))) {}
    Box(const Box& other) : ptr_(std::make_unique<T>(*other.ptr_)) {}
    Box(Box&&) noexcept = default;
    Box& operator=(const Box& other) {
        if (this != &other) {
            ptr_ = std::make_unique<T>(*other.ptr_);
        }
        return *this;
    }
    Box& operator=(Box&&) noexcept = default;
    ~Box() = default;

    T& operator*() { return *ptr_; }
    const T& operator*() const { return *ptr_; }

private:
    std::unique_ptr<T> ptr_;
};

class Value {
public:
    using Storage = std::variant<std::string, std::int64_t, double, bool, Box<Array>, Box<Table>>;

    Value() : data_(std::in_place_type<Box<Table>>, Table{}) {}
    Value(std::string v) : data_(std::in_place_type<std::string>, std::move(v)) {}
    Value(const char* v) : data_(std::in_place_type<std::string>, v) {}
    Value(std::int64_t v) : data_(std::in_place_type<std::int64_t>, v) {}
    Value(double v) : data_(std::in_place_type<double>, v) {}
    Value(bool v) : data_(std::in_place_type<bool>, v) {}
    Value(Array v) : data_(std::in_place_type<Box<Array>>, std::move(v)) {}
    Value(Table v) : data_(std::in_place_type<Box<Table>>, std::move(v)) {}

    [[nodiscard]] bool is_string() const { return std::holds_alternative<std::string>(data_); }
    [[nodiscard]] bool is_integer() const { return std::holds_alternative<std::int64_t>(data_); }
    [[nodiscard]] bool is_float() const { return std::holds_alternative<double>(data_); }
    [[nodiscard]] bool is_bool() const { return std::holds_alternative<bool>(data_); }
    [[nodiscard]] bool is_array() const { return std::holds_alternative<Box<Array>>(data_); }
    [[nodiscard]] bool is_table() const { return std::holds_alternative<Box<Table>>(data_); }

    // Accessors require the matching is_*() to be true.
    [[nodiscard]] const std::string& as_string() const { return std::get<std::string>(data_); }
    [[nodiscard]] std::int64_t as_integer() const { return std::get<std::int64_t>(data_); }
    [[nodiscard]] double as_float() const { return std::get<double>(data_); }
    [[nodiscard]] bool as_bool() const { return std::get<bool>(data_); }
    [[nodiscard]] const Array& as_array() const { return *std::get<Box<Array>>(data_); }
    [[nodiscard]] Array& as_array() { return *std::get<Box<Array>>(data_); }
    [[nodiscard]] const Table& as_table() const { return *std::get<Box<Table>>(data_); }
    [[nodiscard]] Table& as_table() { return *std::get<Box<Table>>(data_); }

    /// Looks up a key if this is a table; returns nullptr otherwise or when missing.
    [[nodiscard]] const Value* find(std::string_view key) const;

    /// Human-readable type name, used in error messages.
    [[nodiscard]] std::string_view type_name() const;

    /** @brief The line of the document the value's key (or table header) is on; 0 if it wasn't parsed. */
    [[nodiscard]] std::size_t line() const { return line_; }
    /** @brief Records the line of the value's key: the parser does, for messages that point into a file. */
    void set_line(std::size_t line) { line_ = line; }

private:
    Storage data_;
    std::size_t line_ = 0;
};

/// Looks up a key in a table; nullptr when missing.
const Value* find(const Table& table, std::string_view key);

/**
 * @brief Looks up a dotted path of keys, such as {"profile", "asan", "sanitizers"}.
 *
 * Arrays of tables are searched through their last element, as a header that opens one
 * would; inline tables like any other.
 *
 * @param table The document
 * @param path The keys, outermost first
 * @return The value, or nullptr when a key is missing or isn't a table on the way
 */
const Value* find_path(const Table& table, std::initializer_list<std::string_view> path);

/// Parses a TOML document. Errors read "<source>:<line>:<col>: ...".
Result<Table> parse(std::string_view text, std::string_view source_name = "<input>");

/// Reads and parses a file.
Result<Table> parse_file(const std::filesystem::path& path);

/// Quotes a string as a TOML basic string.
std::string quote(std::string_view s);

/// Returns true if `key` can be written as a bare key.
bool is_bare_key(std::string_view key);

/// Writes a key, quoting it if needed.
std::string format_key(std::string_view key);

} // namespace cx::toml

/**
 * @file toml_schema.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Schema checks for TOML tables, shared by cx.toml and the configuration files.
 *
 * Unknown keys are warnings, keys of the wrong type are errors.
 */
#pragma once

#include "cx/formats/toml.hpp"
#include "cx/support/error.hpp"

#include <cstdint>
#include <expected>
#include <format>
#include <functional>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cx::toml_schema {

enum class Kind { String, Bool, Integer, StringArray, Table, Any };

struct Field {
    std::string_view key;
    Kind kind;
};

/// A TOML table whose keys have been checked against a schema. After validate()
/// succeeds, every accessor is infallible.
class TableView {
public:
    /// Checks `table` against `schema`. `context` is the dotted path of the table
    /// ("" for the document) and `what` names the kind of file in warnings
    /// ("manifest" -> "unused manifest key `x`"); a non-empty `where` is appended
    /// to them (" in `<file>`").
    static Result<TableView> validate(const toml::Table& table, std::string context,
                                      std::initializer_list<Field> schema, std::string_view what = "manifest",
                                      std::string_view where = "");

    [[nodiscard]] const toml::Value* get(std::string_view key) const { return toml::find(*table_, key); }
    [[nodiscard]] std::optional<std::string> string(std::string_view key) const;
    [[nodiscard]] std::optional<bool> boolean(std::string_view key) const;
    [[nodiscard]] std::optional<std::int64_t> integer(std::string_view key) const;
    [[nodiscard]] std::vector<std::string> strings(std::string_view key) const;
    [[nodiscard]] const toml::Table* table(std::string_view key) const;

    /**
     * @brief For use with `transform_error`: places an error that has no place yet at the value of a key.
     *
     * @param key The key; a missing one changes nothing
     * @param label What to write under the value
     * @return The function
     */
    [[nodiscard]] auto located(std::string_view key, std::string label) const {
        const auto* value = get(key);
        return toml::located(value != nullptr ? *value : toml::Value{}, std::move(label));
    }

    /**
     * @brief For use with `transform_error`: toml::one_of for the value of a key.
     *
     * @param key The key; a missing one changes nothing
     * @param known The strings the value can be
     * @return The function
     */
    [[nodiscard]] std::function<Error(Error)> one_of(std::string_view key,
                                                     const std::vector<std::string>& known) const {
        const auto* value = get(key);
        return toml::one_of(value != nullptr ? *value : toml::Value{}, known);
    }

    /**
     * @brief Creates an error result placed at the value of a key:
     * `return t.fail_at("name", "not a valid name", "...");`
     *
     * @param key The key; when it is missing, the error has no place
     * @param label What to write under the value: a few words
     * @param fmt The message's format string
     * @param args Its arguments
     * @return The error result
     */
    template <typename... Args>
    [[nodiscard]] std::unexpected<Error> fail_at(std::string_view key, std::string label,
                                                 std::format_string<Args...> fmt, Args&&... args) const {
        return std::unexpected(located(key, std::move(label))(Error{std::format(fmt, std::forward<Args>(args)...)}));
    }

    /**
     * @brief Like fail_at, for one string in the array of a key.
     *
     * @param key The key
     * @param item The string; the whole value is marked if it isn't in the array
     * @param label What to write under it: a few words
     * @param fmt The message's format string
     * @param args Its arguments
     * @return The error result
     */
    template <typename... Args>
    [[nodiscard]] std::unexpected<Error> fail_at_item(std::string_view key, std::string_view item, std::string label,
                                                      std::format_string<Args...> fmt, Args&&... args) const {
        Error error{std::format(fmt, std::forward<Args>(args)...)};
        if (const auto* value = get(key); value != nullptr && value->is_array()) {
            for (const auto& element : value->as_array()) {
                if (element.is_string() && element.as_string() == item) {
                    return std::unexpected(toml::located(element, std::move(label))(std::move(error)));
                }
            }
        }
        return std::unexpected(located(key, std::move(label))(std::move(error)));
    }

    /**
     * @brief Creates an error result about keys that don't go together, placed at each that is set.
     *
     * @param keys The keys; missing ones are left out
     * @param label What to write under each value
     * @param fmt The message's format string
     * @param args Its arguments
     * @return The error result
     */
    template <typename... Args>
    [[nodiscard]] std::unexpected<Error> fail_at_each(std::initializer_list<std::string_view> keys,
                                                      const std::string& label, std::format_string<Args...> fmt,
                                                      Args&&... args) const {
        Error error{std::format(fmt, std::forward<Args>(args)...)};
        for (const auto key : keys) {
            const auto* value = get(key);
            if (value == nullptr || value->span().length == 0) {
                continue;
            }
            error = error.location() ? std::move(error).also_at(value->span(), label)
                                     : std::move(error).at(value->span(), label);
        }
        return std::unexpected(std::move(error));
    }

    /// `key` prefixed with the table's context: "package.name".
    [[nodiscard]] std::string qualified(std::string_view key) const;
    [[nodiscard]] const std::string& context() const { return context_; }

private:
    TableView(const toml::Table& table, std::string context) : table_(&table), context_(std::move(context)) {}

    [[nodiscard]] Result<void> check(std::string_view key, const toml::Value& v, Kind kind) const;

    const toml::Table* table_;
    std::string context_;
};

} // namespace cx::toml_schema

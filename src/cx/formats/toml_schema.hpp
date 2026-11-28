#pragma once

// Schema checks for TOML tables, shared by cx.toml and the configuration files:
// unknown keys are warnings, keys of the wrong type are errors.

#include "cx/formats/toml.hpp"
#include "cx/support/error.hpp"

#include <cstdint>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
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

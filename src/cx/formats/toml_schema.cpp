/**
 * @file toml_schema.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Schema checks for TOML tables.
 */
#include "cx/formats/toml_schema.hpp"

#include "cx/support/term.hpp"

#include <algorithm>
#include <format>

namespace cx::toml_schema {

Result<TableView> TableView::validate(const toml::Table& table, std::string context,
                                      std::initializer_list<Field> schema, std::string_view what,
                                      std::string_view where) {
    TableView view{table, std::move(context)};
    for (const auto& [key, value] : table) {
        auto field = std::ranges::find(schema, std::string_view{key}, &Field::key);
        if (field == schema.end()) {
            term::warn(std::format("unused {} key `{}`{}{}", what, view.qualified(key), where.empty() ? "" : " in ",
                                   where));
            continue;
        }
        if (auto checked = view.check(key, value, field->kind); !checked) {
            return forward_error(checked);
        }
    }
    return view;
}

std::optional<std::string> TableView::string(std::string_view key) const {
    const auto* v = get(key);
    return v != nullptr ? std::optional{v->as_string()} : std::nullopt;
}

std::optional<bool> TableView::boolean(std::string_view key) const {
    const auto* v = get(key);
    return v != nullptr ? std::optional{v->as_bool()} : std::nullopt;
}

std::optional<std::int64_t> TableView::integer(std::string_view key) const {
    const auto* v = get(key);
    return v != nullptr ? std::optional{v->as_integer()} : std::nullopt;
}

std::vector<std::string> TableView::strings(std::string_view key) const {
    std::vector<std::string> out;
    if (const auto* v = get(key)) {
        for (const auto& item : v->as_array()) {
            out.push_back(item.as_string());
        }
    }
    return out;
}

const toml::Table* TableView::table(std::string_view key) const {
    const auto* v = get(key);
    return v != nullptr ? &v->as_table() : nullptr;
}

std::string TableView::qualified(std::string_view key) const {
    return context_.empty() ? std::string{key} : std::format("{}.{}", context_, key);
}

Result<void> TableView::check(std::string_view key, const toml::Value& v, Kind kind) const {
    const auto mismatch = [&](std::string_view expected, const toml::Value& got) -> Result<void> {
        return std::unexpected(
            Error{std::format("`{}` must be {}, found {}", qualified(key), expected, got.type_name())}.at(
                got.span(), std::format("expected {}", expected)));
    };
    switch (kind) {
    case Kind::String: return v.is_string() ? Result<void>{} : mismatch("a string", v);
    case Kind::Bool: return v.is_bool() ? Result<void>{} : mismatch("a boolean", v);
    case Kind::Integer: return v.is_integer() ? Result<void>{} : mismatch("an integer", v);
    case Kind::Table: return v.is_table() ? Result<void>{} : mismatch("a table", v);
    case Kind::Any: return {};
    case Kind::StringArray:
        if (!v.is_array()) {
            return mismatch("an array of strings", v);
        }
        for (const auto& item : v.as_array()) {
            if (!item.is_string()) {
                return mismatch("an array of strings", item);
            }
        }
        return {};
    }
    return {};
}

} // namespace cx::toml_schema

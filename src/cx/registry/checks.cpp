/**
 * @file checks.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Reading and writing `checks.toml`.
 */
#include "cx/registry/checks.hpp"

#include "cx/formats/toml.hpp"
#include "cx/support/fs.hpp"
#include "cx/support/time.hpp"

#include <algorithm>
#include <format>
#include <optional>
#include <tuple>

namespace cx::registry {

Result<std::vector<Check>> parse_checks(std::string_view text, std::string_view source) {
    return toml::parse(text, source).and_then([&](const toml::Table& doc) -> Result<std::vector<Check>> {
        std::vector<Check> out;
        const auto* checks = toml::find(doc, "check");
        if (checks == nullptr) {
            return out;
        }
        if (!checks->is_array()) {
            return fail("`{}`: `check` must be an array of tables (`[[check]]`)", source);
        }
        for (const auto& item : checks->as_array()) {
            const auto get = [&](std::string_view key) -> std::optional<std::string> {
                const auto* value = item.is_table() ? item.find(key) : nullptr;
                return value != nullptr && value->is_string() ? std::optional{value->as_string()} : std::nullopt;
            };
            const auto name = get("name");
            const auto version = get("version");
            const auto platform = get("platform");
            const auto checked = get("checked");
            const auto* ok = item.is_table() ? item.find("ok") : nullptr;
            if (!name || !version || !platform || !checked || ok == nullptr || !ok->is_bool()) {
                return fail("`{}`: every `[[check]]` needs `name`, `version`, `platform`, `ok` and `checked`", source);
            }
            auto time = time::parse_rfc3339(*checked);
            if (!time) {
                return std::unexpected(std::move(time).error().with_context(std::format("`{}`", source)));
            }
            out.push_back({*name, *version, *platform, ok->as_bool(), *time});
        }
        return out;
    });
}

std::string serialize_checks(std::vector<Check> checks) {
    std::ranges::sort(checks, {}, [](const Check& c) { return std::tie(c.name, c.version, c.platform); });
    std::string out = "# Where the versions of this index were built last. Written by `cx index check --record`.\n";
    for (const auto& c : checks) {
        out += std::format("\n[[check]]\nname = {}\nversion = {}\nplatform = {}\nok = {}\nchecked = {}\n",
                           toml::quote(c.name), toml::quote(c.version), toml::quote(c.platform), c.ok,
                           toml::quote(time::format_rfc3339(c.checked)));
    }
    return out;
}

Result<std::vector<Check>> load_checks(const Storage& storage) {
    return storage.read(std::string{kChecksFile}).and_then([](const std::optional<std::string>& text) {
        return parse_checks(text.value_or(""), kChecksFile);
    });
}

Result<std::vector<Check>> load_checks(const std::filesystem::path& root) { return load_checks(LocalStorage{root}); }

Result<void> record_check(Storage& storage, const Check& check) {
    return load_checks(storage).and_then([&](std::vector<Check> checks) {
        std::erase_if(checks, [&](const Check& c) {
            return c.name == check.name && c.version == check.version && c.platform == check.platform;
        });
        checks.push_back(check);
        return storage.write(std::string{kChecksFile}, serialize_checks(std::move(checks)));
    });
}

Result<void> record_check(const std::filesystem::path& root, const Check& check) {
    LocalStorage storage{root};
    return record_check(storage, check);
}

} // namespace cx::registry

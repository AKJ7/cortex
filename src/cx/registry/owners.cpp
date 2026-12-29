/**
 * @file owners.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Reading and writing the owners and users files, ownership checks and the audit log.
 */
#include "cx/registry/owners.hpp"

#include "cx/formats/toml.hpp"
#include "cx/formats/toml_schema.hpp"
#include "cx/project/manifest.hpp"
#include "cx/support/fs.hpp"
#include "cx/support/time.hpp"

#include <algorithm>
#include <chrono>
#include <format>

namespace cx::registry::owners {
namespace {

using toml_schema::Kind;
using toml_schema::TableView;

constexpr std::string_view kTeamPrefix = "team:";

std::string list(const std::vector<std::string>& items) {
    std::string out = "[";
    for (std::size_t i = 0; i < items.size(); ++i) {
        out += (i == 0 ? "" : ", ") + toml::quote(items[i]);
    }
    return out + "]";
}

/// `[[<key>]]` tables of a document; an error when `key` is something else.
Result<std::vector<const toml::Table*>> tables(const toml::Table& doc, std::string_view key, std::string_view origin) {
    std::vector<const toml::Table*> out;
    const auto* value = toml::find(doc, std::string{key});
    if (value == nullptr) {
        return out;
    }
    if (!value->is_array()) {
        return fail("in `{}`: `{}` must be an array of tables: write `[[{}]]`", origin, key, key);
    }
    for (const auto& item : value->as_array()) {
        if (!item.is_table()) {
            return fail("in `{}`: `{}` must be an array of tables: write `[[{}]]`", origin, key, key);
        }
        out.push_back(&item.as_table());
    }
    return out;
}

/// `[<section>] <package or scope> = ["alice", "team:infra"]`.
Result<Owners> parse_table(std::string_view text, std::string_view origin, std::string_view section) {
    return toml::parse(text, origin).and_then([&](const toml::Table& doc) -> Result<Owners> {
        auto top = TableView::validate(doc, "", {{std::string{section}, Kind::Table}}, "owners file", origin);
        if (!top) {
            return forward_error(top);
        }
        Owners out;
        const auto* table = top->table(std::string{section});
        if (table == nullptr) {
            return out;
        }
        for (const auto& [package, value] : *table) {
            if (!value.is_array()) {
                return fail("in `{}`: the owners of `{}` must be a list, e.g. [\"alice\", \"team:infra\"]", origin,
                            package);
            }
            std::vector<std::string> names;
            for (const auto& item : value.as_array()) {
                if (!item.is_string()) {
                    return fail("in `{}`: the owners of `{}` must be strings", origin, package);
                }
                names.push_back(item.as_string());
            }
            std::ranges::sort(names);
            out.emplace(package, std::move(names));
        }
        return out;
    });
}

std::string format_table(const Owners& owners, std::string_view section, std::string_view header) {
    auto out = std::format("{}\n[{}]\n", header, section);
    for (const auto& [package, names] : owners) {
        auto sorted = names;
        std::ranges::sort(sorted);
        out += std::format("{} = {}\n", toml::format_key(package), list(sorted));
    }
    return out;
}

} // namespace

bool Users::has_user(std::string_view name) const { return std::ranges::contains(users, name); }

const Team* Users::find_team(std::string_view name) const {
    const auto it = std::ranges::find(teams, name, &Team::name);
    return it == teams.end() ? nullptr : &*it;
}

Result<Users> parse_users(std::string_view text, std::string_view origin) {
    return toml::parse(text, origin).and_then([&](const toml::Table& doc) -> Result<Users> {
        auto top = TableView::validate(doc, "", {{"user", Kind::Any}, {"team", Kind::Any}}, "users file", origin);
        if (!top) {
            return forward_error(top);
        }
        Users out;
        auto users = tables(doc, "user", origin);
        if (!users) {
            return forward_error(users);
        }
        for (const auto* table : *users) {
            auto view = TableView::validate(*table, "user", {{"name", Kind::String}}, "users file", origin);
            if (!view) {
                return forward_error(view);
            }
            const auto name = view->string("name").value_or("");
            if (!is_valid_name(name)) {
                return fail("in `{}`: every `[[user]]` needs a `name` (letters, digits, `-` and `_`)", origin);
            }
            out.users.push_back(name);
        }
        auto teams = tables(doc, "team", origin);
        if (!teams) {
            return forward_error(teams);
        }
        for (const auto* table : *teams) {
            auto view = TableView::validate(*table, "team", {{"name", Kind::String}, {"members", Kind::StringArray}},
                                            "users file", origin);
            if (!view) {
                return forward_error(view);
            }
            Team team{.name = view->string("name").value_or(""), .members = view->strings("members")};
            if (!is_valid_name(team.name)) {
                return fail("in `{}`: every `[[team]]` needs a `name` (letters, digits, `-` and `_`)", origin);
            }
            for (const auto& member : team.members) {
                if (!out.has_user(member)) {
                    return fail("in `{}`: team `{}` has the member `{}`, who isn't a `[[user]]`", origin, team.name,
                                member);
                }
            }
            out.teams.push_back(std::move(team));
        }
        return out;
    });
}

std::string format_users(const Users& users) {
    auto names = users.users;
    std::ranges::sort(names);
    auto teams = users.teams;
    std::ranges::sort(teams, {}, &Team::name);
    std::string out = "# cx-registry users and teams. Manage with `cx-registry user` and `cx-registry team`.\n";
    for (const auto& name : names) {
        out += std::format("\n[[user]]\nname = {}\n", toml::quote(name));
    }
    for (auto& team : teams) {
        std::ranges::sort(team.members);
        out += std::format("\n[[team]]\nname = {}\nmembers = {}\n", toml::quote(team.name), list(team.members));
    }
    return out;
}

Result<Owners> parse_owners(std::string_view text, std::string_view origin) {
    return parse_table(text, origin, "owners");
}

std::string format_owners(const Owners& owners) {
    return format_table(owners, "owners",
                        "# cx-registry package owners. Manage with `cx owner` or `cx-registry owner`.\n");
}

Result<Owners> parse_scopes(std::string_view text, std::string_view origin) {
    return parse_table(text, origin, "scopes").and_then([&](Owners scopes) -> Result<Owners> {
        for (const auto& [scope, _] : scopes) {
            // The rules for a scope are those of a scoped package's name.
            if (const auto example = scope + "/package"; !is_valid_name(scope) || !is_valid_package_name(example)) {
                return fail("in `{}`: invalid scope `{}`: {}", origin, scope,
                            is_valid_name(scope) ? package_name_rule(example) : "it is one plain name, without a `/`");
            }
        }
        return scopes;
    });
}

std::string format_scopes(const Owners& scopes) {
    return format_table(scopes, "scopes", "# cx-registry scopes and their owners. Manage with `cx-registry scope`.\n");
}

std::vector<std::string> all_owners(const Owners& owners, const Owners& scopes, std::string_view package) {
    std::vector<std::string> out;
    if (const auto it = owners.find(package); it != owners.end()) {
        out = it->second;
    }
    if (const auto it = scopes.find(package_scope(package)); it != scopes.end()) {
        out.insert(out.end(), it->second.begin(), it->second.end());
    }
    std::ranges::sort(out);
    const auto repeated = std::ranges::unique(out);
    out.erase(repeated.begin(), repeated.end());
    return out;
}

Result<Users> load_users(const std::filesystem::path& file) {
    return !fs::exists(file) ? Users{} : fs::read_file(file).and_then([&](const std::string& text) {
        return parse_users(text, file.string());
    });
}

Result<Owners> load_owners(const std::filesystem::path& file) {
    return !fs::exists(file) ? Owners{} : fs::read_file(file).and_then([&](const std::string& text) {
        return parse_owners(text, file.string());
    });
}

Result<Owners> load_scopes(const std::filesystem::path& file) {
    return !fs::exists(file) ? Owners{} : fs::read_file(file).and_then([&](const std::string& text) {
        return parse_scopes(text, file.string());
    });
}

bool owns(const Owners& owners, const Users& users, std::string_view package, std::string_view user) {
    const auto it = owners.find(package);
    if (it == owners.end() || !users.has_user(user)) {
        return false;
    }
    return std::ranges::any_of(it->second, [&](const std::string& owner) {
        if (owner == user) {
            return true;
        }
        if (!owner.starts_with(kTeamPrefix)) {
            return false;
        }
        const auto* team = users.find_team(std::string_view{owner}.substr(kTeamPrefix.size()));
        return team != nullptr && std::ranges::contains(team->members, user);
    });
}

Result<void> check_owner(const Users& users, std::string_view owner) {
    if (owner.starts_with(kTeamPrefix)) {
        const auto team = owner.substr(kTeamPrefix.size());
        if (users.find_team(team) == nullptr) {
            return fail("there is no team `{0}` on this registry; an administrator creates it with `cx-registry team "
                        "add <ROOT> {0} --member <USER>`",
                        team);
        }
        return {};
    }
    if (!users.has_user(owner)) {
        return fail("there is no user `{0}` on this registry; an administrator creates it with `cx-registry user add "
                    "<ROOT> {0}`",
                    owner);
    }
    return {};
}

Result<std::vector<std::string>> parse_owner_list(std::string_view text, bool allow_empty) {
    return toml::parse(text, "the request").and_then([&](const toml::Table& doc) -> Result<std::vector<std::string>> {
        auto view = TableView::validate(doc, "", {{"owners", Kind::StringArray}}, "request", "the request");
        if (!view) {
            return forward_error(view);
        }
        auto names = view->strings("owners");
        if (names.empty() && !allow_empty) {
            return fail("the request must list owners: `owners = [\"alice\"]`");
        }
        return names;
    });
}

std::string format_owner_list(const std::vector<std::string>& names) {
    return std::format("owners = {}\n", list(names));
}

std::string format_event(const Event& event, std::string_view time) {
    std::string out = std::format("\n[[event]]\ntime = {}\naction = {}\npackage = {}\n", toml::quote(time),
                                  toml::quote(event.action), toml::quote(event.package));
    if (!event.detail.empty()) {
        out += std::format("detail = {}\n", toml::quote(event.detail));
    }
    if (!event.user.empty()) {
        out += std::format("user = {}\n", toml::quote(event.user));
    }
    out += std::format("token = {}\n", toml::quote(event.token));
    if (event.size) {
        out += std::format("size = {}\n", *event.size);
    }
    return out;
}

Result<std::vector<Event>> parse_log(std::string_view text, std::string_view origin) {
    return toml::parse(text, origin).and_then([&](const toml::Table& doc) -> Result<std::vector<Event>> {
        std::vector<Event> out;
        const auto* events = toml::find(doc, "event");
        if (events == nullptr) {
            return out;
        }
        if (!events->is_array()) {
            return fail("in `{}`: `event` must be an array of tables (`[[event]]`)", origin);
        }
        for (const auto& item : events->as_array()) {
            const auto field = [&](std::string_view key) -> std::string {
                const auto* value = item.is_table() ? item.find(key) : nullptr;
                return value != nullptr && value->is_string() ? value->as_string() : std::string{};
            };
            Event event{.action = field("action"),
                        .package = field("package"),
                        .detail = field("detail"),
                        .user = field("user"),
                        .token = field("token")};
            const auto time = time::parse_rfc3339(field("time"));
            if (event.action.empty() || !time) {
                return fail("in `{}`: every `[[event]]` needs an `action` and a `time`", origin);
            }
            event.time = *time;
            if (const auto* size = item.find("size");
                size != nullptr && size->is_integer() && size->as_integer() >= 0) {
                event.size = static_cast<std::uint64_t>(size->as_integer());
            }
            out.push_back(std::move(event));
        }
        return out;
    });
}

Result<void> log(const std::filesystem::path& file, const Event& event) {
    const auto now = std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now());
    return fs::append_file(file, format_event(event, std::format("{:%FT%TZ}", now)));
}

} // namespace cx::registry::owners

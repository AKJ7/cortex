/**
 * @file accounts.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief GitHub's sign-in, sessions, and the files that connect GitHub accounts with users.
 */
#include "cx/registry/accounts.hpp"

#include "cx/formats/json.hpp"
#include "cx/formats/sha256.hpp"
#include "cx/formats/toml.hpp"
#include "cx/formats/toml_schema.hpp"
#include "cx/project/manifest.hpp"
#include "cx/registry/server.hpp"
#include "cx/support/time.hpp"

#include <algorithm>
#include <cctype>
#include <format>
#include <random>
#include <ranges>
#include <utility>

namespace cx::registry::accounts {
namespace {

std::string lower(std::string_view text) {
    std::string out{text};
    std::ranges::transform(out, out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

/// A value in a form body or query string.
std::string form_encode(std::string_view text) {
    std::string out;
    for (const char c : text) {
        if (std::isalnum(static_cast<unsigned char>(c)) != 0 || std::string_view{"-_.~"}.contains(c)) {
            out += c;
        } else {
            out += std::format("%{:02X}", static_cast<unsigned>(static_cast<unsigned char>(c)));
        }
    }
    return out;
}

/// A JSON document of GitHub's API.
Result<json::Value> api_get(const Settings& settings, const std::string& path, const std::string& token,
                            const Fetch& fetch) {
    return fetch({.url = settings.api + path, .token = token})
        .and_then([&](const http::Response& response) -> Result<json::Value> {
            if (!response.ok()) {
                return fail_kind(ErrorKind::Network, "GitHub answered HTTP {} to `{}`", response.status, path);
            }
            return json::parse(response.body);
        });
}

std::string text_of(const json::Value& object, std::string_view key) {
    const auto* value = object.find(key);
    const auto* text = value != nullptr ? value->as_string() : nullptr;
    return text != nullptr ? *text : std::string{};
}

} // namespace

Result<Settings> parse_settings(std::string_view text, std::string_view origin) {
    using toml_schema::Kind;
    using toml_schema::TableView;
    return toml::parse(text, origin).and_then([&](const toml::Table& doc) {
        return TableView::validate(doc, "",
                                   {{"client-id", Kind::String},
                                    {"min-account-age", Kind::String},
                                    {"scoped-only", Kind::Bool},
                                    {"url", Kind::String},
                                    {"api", Kind::String}},
                                   "GitHub settings", origin)
            .and_then([&](const TableView& view) -> Result<Settings> {
                Settings out;
                out.client_id = view.string("client-id").value_or("");
                if (out.client_id.empty()) {
                    return fail("in `{}`: `client-id` is missing; it is on the page of your OAuth app "
                                "(https://github.com/settings/developers)",
                                origin);
                }
                if (const auto age = view.string("min-account-age")) {
                    auto seconds = time::parse_duration(*age);
                    if (!seconds) {
                        return std::unexpected(
                            std::move(seconds).error().with_context(std::format("`min-account-age` in `{}`", origin)));
                    }
                    out.min_account_age = *seconds;
                }
                out.scoped_only = view.boolean("scoped-only").value_or(false);
                for (const auto& [key, to] : {std::pair{"url", &Settings::url}, std::pair{"api", &Settings::api}}) {
                    auto value = view.string(key);
                    if (!value) {
                        continue;
                    }
                    if (!http::is_http_url(*value)) {
                        return fail("in `{}`: `{}` must be an https:// address, not `{}`", origin, key, *value);
                    }
                    while (value->ends_with('/')) {
                        value->pop_back();
                    }
                    out.*to = std::move(*value);
                }
                return out;
            });
    });
}

Result<Links> parse_links(std::string_view text, std::string_view origin) {
    return toml::parse(text, origin).and_then([&](const toml::Table& doc) -> Result<Links> {
        Links out;
        const auto* github = toml::find(doc, "github");
        if (github == nullptr) {
            return out;
        }
        if (!github->is_table()) {
            return fail("in `{}`: `github` must be a table of account numbers and users", origin);
        }
        for (const auto& [id, user] : github->as_table()) {
            const bool number = !id.empty() && std::ranges::all_of(id, [](char c) { return c >= '0' && c <= '9'; });
            if (!number || !user.is_string() || !is_valid_name(user.as_string())) {
                return fail("in `{}`: `{}` must be a GitHub account's number with a user's name", origin, id);
            }
            out.emplace(id, user.as_string());
        }
        return out;
    });
}

std::string format_links(const Links& links) {
    std::string out = "# Which GitHub account (by its number) is which user. Written by cx-registry.\n\n[github]\n";
    for (const auto& [id, user] : links) {
        out += std::format("{} = {}\n", toml::quote(id), toml::quote(user));
    }
    return out;
}

Result<Identity> identify(const Settings& settings, const std::string& code, const std::string& redirect,
                          const Fetch& fetch) {
    return fetch({.url = settings.url + "/login/oauth/access_token",
                  .method = "POST",
                  .body = std::format("client_id={}&client_secret={}&code={}&redirect_uri={}",
                                      form_encode(settings.client_id), form_encode(settings.client_secret),
                                      form_encode(code), form_encode(redirect)),
                  .content_type = "application/x-www-form-urlencoded"})
        .and_then([&](const http::Response& response) -> Result<Identity> {
            // GitHub reports a bad code with a 200, too; its text is not shown, as it may repeat the request.
            const auto token = server::query_param(response.body, "access_token").value_or("");
            if (!response.ok() || token.empty()) {
                return fail("GitHub didn't accept the sign-in; try again");
            }
            auto user = api_get(settings, "/user", token, fetch);
            if (!user) {
                return forward_error(user);
            }
            const auto* id = user->find("id");
            const auto number = id != nullptr ? id->dump() : std::string{};
            const auto created = time::parse_rfc3339(text_of(*user, "created_at"));
            Identity out{.id = number, .login = text_of(*user, "login"), .created = created.value_or(0)};
            const bool whole =
                !number.empty() && std::ranges::all_of(number, [](char c) { return c >= '0' && c <= '9'; });
            if (!whole || out.login.empty() || !created) {
                return fail("GitHub's answer about the account is incomplete");
            }
            // One page: an account that administers more than a hundred organizations asks the administrator.
            auto memberships = api_get(settings, "/user/memberships/orgs?state=active&per_page=100", token, fetch);
            if (!memberships) {
                return forward_error(memberships);
            }
            if (const auto* list = memberships->as_array()) {
                for (const auto& membership : *list) {
                    const auto* organization = membership.find("organization");
                    if (organization != nullptr && text_of(membership, "role") == "admin" &&
                        text_of(membership, "state") == "active") {
                        out.organizations.push_back(text_of(*organization, "login"));
                    }
                }
            }
            return out;
        });
}

std::string user_name(std::string_view login) {
    const auto name = lower(login);
    return is_valid_name(name) ? name : "gh-" + name;
}

Result<SignIn> sign_in(const Identity& identity, const Settings& settings, std::int64_t now, owners::Users& users,
                       Links& links) {
    if (const auto known = links.find(identity.id); known != links.end()) {
        if (!users.has_user(known->second)) {
            return fail("the account `{}` was removed from this registry", known->second);
        }
        return SignIn{.user = known->second};
    }
    if (now - identity.created < settings.min_account_age) {
        const auto days = (settings.min_account_age + 86399) / 86400;
        return fail("this registry takes GitHub accounts that are at least {} days old", days);
    }
    const auto name = user_name(identity.login);
    if (!is_valid_name(name)) {
        return fail("the GitHub name `{}` can't be a user name here", identity.login);
    }
    // Names that differ only in case look the same to people.
    if (std::ranges::any_of(users.users, [&](const std::string& user) { return lower(user) == name; })) {
        return fail("there is a user `{}` already, who isn't connected to your GitHub account; if that is you, ask "
                    "the registry's administrator to connect it (`cx-registry user link <ROOT> {} --github-id {}`)",
                    name, name, identity.id);
    }
    users.users.push_back(name);
    links.emplace(identity.id, name);
    return SignIn{.user = name, .created = true};
}

std::string Sessions::start(Session session, std::int64_t now) {
    auto secret = random_secret();
    session.form_token = random_secret();
    session.expires = now + kLifetime;
    const std::scoped_lock guard{lock_};
    std::erase_if(sessions_, [&](const auto& entry) { return entry.second.expires <= now; });
    sessions_.insert_or_assign(sha256_hex(secret), std::move(session));
    return secret;
}

std::optional<Session> Sessions::find(std::string_view secret, std::int64_t now) {
    const std::scoped_lock guard{lock_};
    const auto it = sessions_.find(sha256_hex(secret));
    return it == sessions_.end() || it->second.expires <= now ? std::nullopt : std::optional{it->second};
}

void Sessions::end(std::string_view secret) {
    const std::scoped_lock guard{lock_};
    sessions_.erase(sha256_hex(secret));
}

std::optional<std::string> cookie(std::string_view header, std::string_view name) {
    for (const auto part : header | std::views::split(';')) {
        std::string_view item{part.begin(), part.end()};
        while (item.starts_with(' ')) {
            item.remove_prefix(1);
        }
        if (item.size() > name.size() && item.starts_with(name) && item[name.size()] == '=') {
            return std::string{item.substr(name.size() + 1)};
        }
    }
    return std::nullopt;
}

std::string random_secret() {
    // std::random_device draws from the operating system, as signing::generate() does.
    std::random_device device;
    std::string out;
    for (int i = 0; i < 8; ++i) {
        out += std::format("{:08x}", device());
    }
    return out;
}

} // namespace cx::registry::accounts

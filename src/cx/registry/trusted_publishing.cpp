/**
 * @file trusted_publishing.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief The trust file, matching identity tokens against it, and the client's token exchange.
 */
#include "cx/registry/trusted_publishing.hpp"

#include "cx/config/config.hpp"
#include "cx/fetch/http.hpp"
#include "cx/formats/json.hpp"
#include "cx/formats/toml.hpp"
#include "cx/formats/toml_schema.hpp"
#include "cx/support/time.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <format>
#include <tuple>

namespace cx::registry::trusted {

namespace {

/** Clock skew between the issuer and this server that is still accepted, in seconds. */
constexpr std::int64_t kLeeway = 60;

std::optional<std::string> environment_variable(const char* name) {
    const char* value = std::getenv(name);
    return value != nullptr && *value != '\0' ? std::optional<std::string>{value} : std::nullopt;
}

/** `?audience=...`: letters, digits and `-._~` stay, everything else is percent-encoded. */
std::string percent_encode(std::string_view text) {
    std::string out;
    for (const char c : text) {
        const auto u = static_cast<unsigned char>(c);
        if ((u >= 'a' && u <= 'z') || (u >= 'A' && u <= 'Z') || (u >= '0' && u <= '9') || c == '-' || c == '.' ||
            c == '_' || c == '~') {
            out += c;
        } else {
            out += std::format("%{:02X}", u);
        }
    }
    return out;
}

/** The host (and port) of a URL: what the registry's identity tokens are issued for. */
std::string host_of(std::string_view url) {
    if (const auto scheme = url.find("://"); scheme != std::string_view::npos) {
        url.remove_prefix(scheme + 3);
    }
    return std::string{url.substr(0, url.find('/'))};
}

/** Whether the token's `aud` (a string or an array of strings) names `audience`. */
bool has_audience(const jwt::Token& token, std::string_view audience) {
    const auto* aud = token.claims.find("aud");
    if (aud == nullptr) {
        return false;
    }
    if (const auto* one = aud->as_string()) {
        return *one == audience;
    }
    if (const auto* many = aud->as_array()) {
        return std::ranges::any_of(*many,
                                   [&](const json::Value& v) { return v.as_string() && *v.as_string() == audience; });
    }
    return false;
}

/** Why an entry doesn't match the token's repository, workflow and environment; nullopt when it does. */
std::optional<std::string> mismatch(const Entry& entry, const jwt::Token& token) {
    const auto repository = token.claim("repository").value_or("");
    if (repository != entry.repository) {
        return std::format("it is from `{}`, not `{}`", repository, entry.repository);
    }
    // `job_workflow_ref` is `<owner>/<repo>/.github/workflows/<file>@<ref>`.
    const auto ref = token.claim("job_workflow_ref").value_or("");
    const auto prefix = std::format("{}/.github/workflows/{}@", entry.repository, entry.workflow);
    if (!ref.starts_with(prefix)) {
        return std::format("its workflow is `{}`, not `{}`", ref.substr(0, ref.find('@')), entry.workflow);
    }
    if (entry.environment && token.claim("environment") != entry.environment) {
        return std::format("it runs in environment `{}`, not `{}`", token.claim("environment").value_or("(none)"),
                           *entry.environment);
    }
    return std::nullopt;
}

} // namespace

Result<Settings> parse(std::string_view text, std::string_view origin) {
    using toml_schema::Kind;
    using toml_schema::TableView;
    return toml::parse(text, origin).and_then([&](const toml::Table& doc) -> Result<Settings> {
        return TableView::validate(doc, "", {{"audience", Kind::String}, {"jwks", Kind::Table}, {"trust", Kind::Any}},
                                   "trusted-publishing file", origin)
            .and_then([&](const TableView& top) -> Result<Settings> {
                Settings out{.audience = top.string("audience"), .jwks = {}, .entries = {}};
                if (const auto* jwks = top.table("jwks")) {
                    for (const auto& [issuer, where] : *jwks) {
                        if (!where.is_string()) {
                            return fail("`jwks.\"{}\"` in `{}` must be a URL or a file", issuer, origin);
                        }
                        out.jwks.emplace(issuer, where.as_string());
                    }
                }
                const auto* trust = top.get("trust");
                if (trust != nullptr && !trust->is_array()) {
                    return fail("`trust` in `{}` must be an array of tables (`[[trust]]`)", origin);
                }
                for (const auto& item : trust == nullptr ? toml::Array{} : trust->as_array()) {
                    const auto field = [&](std::string_view key) -> std::optional<std::string> {
                        const auto* v = item.is_table() ? item.find(key) : nullptr;
                        return v != nullptr && v->is_string() ? std::optional{v->as_string()} : std::nullopt;
                    };
                    Entry entry{.package = field("package").value_or(""),
                                .issuer = field("issuer").value_or(std::string{kGitHubIssuer}),
                                .repository = field("repository").value_or(""),
                                .workflow = field("workflow").value_or(""),
                                .environment = field("environment")};
                    if (entry.package.empty() || entry.repository.empty() || entry.workflow.empty()) {
                        return fail("a `[[trust]]` in `{}` needs `package`, `repository` and `workflow`", origin);
                    }
                    out.entries.push_back(std::move(entry));
                }
                return out;
            });
    });
}

std::string format(Settings settings) {
    std::ranges::sort(settings.entries, {},
                      [](const Entry& e) { return std::tie(e.package, e.issuer, e.repository, e.workflow); });
    std::string out = "# Which CI identities may publish which packages (`cx-registry trust`).\n";
    if (settings.audience) {
        out += std::format("audience = {}\n", toml::quote(*settings.audience));
    }
    if (!settings.jwks.empty()) {
        out += "\n[jwks]\n";
        for (const auto& [issuer, where] : settings.jwks) {
            out += std::format("{} = {}\n", toml::quote(issuer), toml::quote(where));
        }
    }
    for (const auto& e : settings.entries) {
        out += std::format("\n[[trust]]\npackage = {}\n", toml::quote(e.package));
        if (e.issuer != kGitHubIssuer) {
            out += std::format("issuer = {}\n", toml::quote(e.issuer));
        }
        out += std::format("repository = {}\nworkflow = {}\n", toml::quote(e.repository), toml::quote(e.workflow));
        if (e.environment) {
            out += std::format("environment = {}\n", toml::quote(*e.environment));
        }
    }
    return out;
}

Result<std::vector<std::string>> match(const jwt::Token& token, const Settings& settings, std::int64_t now) {
    if (!settings.audience) {
        return fail("trusted publishing is not set up on this registry (no `audience`)");
    }
    if (!has_audience(token, *settings.audience)) {
        return fail("the token is not meant for this registry (its audience isn't `{}`)", *settings.audience);
    }
    const auto expires = token.number("exp");
    if (!expires || *expires + kLeeway < now) {
        return fail("the token has expired");
    }
    if (const auto not_before = token.number("nbf"); not_before && *not_before - kLeeway > now) {
        return fail("the token is not valid yet");
    }
    const auto issuer = token.claim("iss").value_or("");
    std::vector<std::string> packages;
    std::optional<std::string> closest;
    for (const auto& entry : settings.entries) {
        if (entry.issuer != issuer) {
            continue;
        }
        if (auto why = mismatch(entry, token)) {
            closest = closest.value_or(std::format("no trust entry matches: for `{}`, {}", entry.package, *why));
            continue;
        }
        packages.push_back(entry.package);
    }
    if (packages.empty()) {
        return fail("{}", closest.value_or(std::format("no package trusts identities from `{}`", issuer)));
    }
    std::ranges::sort(packages);
    packages.erase(std::ranges::unique(packages).begin(), packages.end());
    return packages;
}

std::string identity(const jwt::Token& token) {
    const auto issuer = token.claim("iss").value_or("");
    const auto ref = token.claim("job_workflow_ref").value_or("");
    const auto at = ref.find('@');
    const auto slash = ref.rfind('/', at);
    std::string out = std::format("{}{} {}", issuer == kGitHubIssuer ? "github:" : issuer + " ",
                                  token.claim("repository").value_or("?"),
                                  slash == std::string::npos ? ref : ref.substr(slash + 1, at - slash - 1));
    if (const auto environment = token.claim("environment")) {
        out += std::format(" (environment {})", *environment);
    }
    return out;
}

bool enabled(const std::optional<std::string>& registry) {
    const auto providers = config::current().providers(registry);
    if (std::ranges::any_of(providers, [](const std::vector<std::string>& p) {
            return !p.empty() && p.front() == "cx:trusted-publishing";
        })) {
        return true;
    }
    std::string variable = "CX_TOKEN";
    if (registry) {
        variable += "_";
        for (const char c : *registry) {
            variable += c == '-' ? '_' : static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        }
    }
    return environment_variable("ACTIONS_ID_TOKEN_REQUEST_URL").has_value() &&
           !environment_variable(variable.c_str()).has_value();
}

Result<std::string> exchange(const Index& index) {
    if (!index.api()) {
        return fail("the registry has no `api`");
    }
    const auto request_url = environment_variable("ACTIONS_ID_TOKEN_REQUEST_URL");
    const auto request_token = environment_variable("ACTIONS_ID_TOKEN_REQUEST_TOKEN");
    if (!request_url || !request_token) {
        return fail("no identity token is available: in GitHub Actions, give the job `permissions: id-token: write`");
    }
    const auto audience = host_of(*index.api());
    http::Request identity_request{.url = std::format("{}{}audience={}", *request_url,
                                                      request_url->contains('?') ? "&" : "?", percent_encode(audience)),
                                   .token = *request_token};
    return http::get(identity_request)
        .and_then([&](const http::Response& response) -> Result<std::string> {
            if (!response.ok()) {
                return fail("the CI's identity token service answered HTTP {}", response.status);
            }
            return json::parse(response.body).and_then([](const json::Value& doc) -> Result<std::string> {
                const auto* value = doc.find("value");
                if (value == nullptr || value->as_string() == nullptr) {
                    return fail("the CI's identity token service sent no `value`");
                }
                return *value->as_string();
            });
        })
        .and_then([&](const std::string& identity_token) {
            const auto url = *index.api() + "/v1/trusted-publishing/token";
            http::Request exchange_request{.url = url,
                                           .method = "POST",
                                           .body = json::Value{json::Object{{"token", identity_token}}}.dump(),
                                           .content_type = "application/json"};
            return http::get(exchange_request).and_then([&](const http::Response& response) -> Result<std::string> {
                if (!response.ok()) {
                    const auto reason = response.body.substr(0, 300);
                    return fail("the registry refused the identity token (HTTP {}){}", response.status,
                                reason.empty() ? std::string{} : ": " + reason);
                }
                return json::parse(response.body).and_then([](const json::Value& doc) -> Result<std::string> {
                    const auto* token = doc.find("token");
                    if (token == nullptr || token->as_string() == nullptr) {
                        return fail("the registry's answer has no `token`");
                    }
                    return *token->as_string();
                });
            });
        });
}

} // namespace cx::registry::trusted

/**
 * @file server_account.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief `cx-registry`'s account pages: signing in with GitHub, tokens, and claiming scopes.
 *
 *   GET  /login, /login/callback     to GitHub and back
 *   GET  /account                    the visitor's packages, tokens and scopes
 *   POST /account/tokens             a new token, shown once
 *   POST /account/tokens/remove      revokes one
 *   POST /account/scopes             claims a scope: the visitor's GitHub name, or an organization they administer
 *   POST /logout
 *
 * The session's cookie is HttpOnly and SameSite=Lax, and every form carries the session's form token.
 */
#include "cx/registry/server.hpp"

#include "cx/config/config.hpp"
#include "cx/formats/sha256.hpp"
#include "cx/project/manifest.hpp"
#include "cx/registry/accounts.hpp"
#include "cx/registry/owners.hpp"
#include "cx/registry/site.hpp"
#include "cx/support/fs.hpp"
#include "cx/support/term.hpp"
#include "cx/support/time.hpp"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <format>
#include <ranges>
#include <string>
#include <utility>

namespace cx::registry::server {
namespace {

constexpr std::string_view kSessionCookie = "cx_session";
constexpr std::string_view kStateCookie = "cx_login";
constexpr std::size_t kMaxTokens = 50;

/// An account page. `body` is HTML, with everything that came from outside escaped.
HttpResponse page(int status, const std::string& title, const std::string& body) {
    return {.status = status,
            .headers = {{"Content-Type", "text/html; charset=utf-8"},
                        {"Cache-Control", "no-store"},
                        {"Referrer-Policy", "no-referrer"},
                        {"Content-Security-Policy", "default-src 'none'; style-src 'self'; form-action 'self'; "
                                                    "base-uri 'none'; frame-ancestors 'none'"}},
            .body = site_page(
                title, "/",
                std::format("<p><a href=\"/\">All packages</a></p>\n<h1>{}</h1>\n{}", escape_html(title), body))};
}

HttpResponse message(int status, const std::string& title, const std::string& text) {
    return page(status, title,
                std::format("<p>{}</p>\n<p><a href=\"/account\">Your account</a></p>\n", escape_html(text)));
}

HttpResponse redirect(std::string to) {
    return {.status = 303, .headers = {{"Location", std::move(to)}, {"Cache-Control", "no-store"}}, .body = {}};
}

std::string set_cookie(std::string_view name, std::string_view value, std::int64_t age, bool secure) {
    return std::format("{}={}; Path=/; Max-Age={}; HttpOnly; SameSite=Lax{}", name, value, age,
                       secure ? "; Secure" : "");
}

std::string joined(const std::vector<std::string>& items, std::string_view none) {
    std::string out;
    for (const auto& item : items) {
        out += (out.empty() ? "" : ", ") + escape_html(item);
    }
    return out.empty() ? std::string{none} : out;
}

std::vector<std::string> words(std::string_view text) {
    std::vector<std::string> out;
    std::string word;
    for (const char c : text) {
        if (std::isspace(static_cast<unsigned char>(c)) == 0 && c != ',') {
            word += c;
        } else if (!word.empty()) {
            out.push_back(std::exchange(word, {}));
        }
    }
    if (!word.empty()) {
        out.push_back(std::move(word));
    }
    return out;
}

/// Whether `scope` can be claimed at all: a valid scope name nobody has.
bool free_scope(const owners::Owners& scopes, const std::string& scope) {
    const auto same = [&](const std::string& other) {
        return std::ranges::equal(other, scope,
                                  [](unsigned char a, unsigned char b) { return std::tolower(a) == std::tolower(b); });
    };
    return is_valid_name(scope) && is_valid_package_name(scope + "/package") &&
           std::ranges::none_of(scopes | std::views::keys, same);
}

} // namespace

HttpResponse Registry::account(const HttpRequest& request) {
    if (!options_.github) {
        return {.status = 404, .headers = {{"Content-Type", "text/plain; charset=utf-8"}}, .body = "not found\n"};
    }
    const bool secure = options_.public_url.starts_with("https://");
    const auto cookies = request.header("cookie").value_or("");
    const auto now = time::system_now();
    const bool post = request.method == "POST";
    if (!post && request.method != "GET" && request.method != "HEAD") {
        return {.status = 405, .headers = {{"Allow", "GET, HEAD, POST"}}, .body = {}};
    }

    if (request.target == "/login" && !post) {
        // GitHub sends the state back; only the browser that started has the same one in its cookie.
        const auto state = accounts::random_secret();
        auto response =
            redirect(std::format("{}/login/oauth/authorize?client_id={}&redirect_uri={}/login/callback"
                                 "&scope=read:org&state={}",
                                 options_.github->url, options_.github->client_id, options_.public_url, state));
        response.headers.emplace_back("Set-Cookie", set_cookie(kStateCookie, state, 600, secure));
        return response;
    }
    if (request.target == "/login/callback" && !post) {
        return login_callback(request);
    }

    const auto secret = accounts::cookie(cookies, kSessionCookie).value_or("");
    const auto session = sessions_->find(secret, now);
    if (!session) {
        return post ? message(403, "Signed out", "Your session has ended; sign in again.") : redirect("/login");
    }
    if (post && query_param(request.body, "form") != session->form_token) {
        return message(403, "Refused", "The form was not sent from this registry's pages.");
    }
    if (request.target == "/logout" && post) {
        sessions_->end(secret);
        auto response = redirect("/");
        response.headers.emplace_back("Set-Cookie", set_cookie(kSessionCookie, "", 0, secure));
        return response;
    }
    if (!post) {
        return request.target == "/account" ? account_page(*session, std::nullopt)
                                            : message(404, "Not found", "There is no such page.");
    }

    const auto lock = lock_writes();
    if (!lock) {
        return message(500, "Error", "The registry's files can't be changed right now.");
    }
    // The administrator may have removed the user since they signed in.
    const auto users = owners::load_users(data_dir() / "users.toml");
    if (!users || !users->has_user(session->user)) {
        return message(403, "Refused", "Your account was removed from this registry.");
    }
    if (request.target == "/account/tokens") {
        return account_add_token(request, *session);
    }
    if (request.target == "/account/tokens/remove") {
        const auto name = query_param(request.body, "name").value_or("");
        auto tokens = load_tokens(options_.tokens_file);
        if (!tokens) {
            return message(500, "Error", "The server's tokens file is invalid.");
        }
        if (std::erase_if(*tokens, [&](const Token& t) { return t.name == name && t.user == session->user; }) == 0) {
            return message(404, "Not found", "You have no such token.");
        }
        if (auto written = config::write_private_file(options_.tokens_file, format_tokens(*tokens)); !written) {
            return message(500, "Error", written.error().message());
        }
        return redirect("/account");
    }
    if (request.target == "/account/scopes") {
        const auto scope = query_param(request.body, "scope").value_or("");
        auto scopes = owners::load_scopes(data_dir() / "scopes.toml");
        if (!scopes) {
            return message(500, "Error", "The server's scopes file is invalid.");
        }
        if (!std::ranges::contains(session->claimable, scope)) {
            return message(403, "Refused",
                           "You can claim your GitHub name and the organizations you administer. Sign in again if "
                           "that changed.");
        }
        if (!free_scope(*scopes, scope)) {
            return message(409, "Not available", std::format("The scope {} exists already, or is reserved.", scope));
        }
        scopes->emplace(scope, std::vector<std::string>{session->user});
        if (auto written = fs::write_file(data_dir() / "scopes.toml", owners::format_scopes(*scopes)); !written) {
            return message(500, "Error", written.error().message());
        }
        log("scope-add", scope, session->user, web_token(*session));
        return redirect("/account");
    }
    return message(404, "Not found", "There is no such page.");
}

Token Registry::web_token(const accounts::Session& session) {
    return {.name = "website: github:" + session.login, .sha256 = {}, .scopes = {}, .user = session.user};
}

HttpResponse Registry::login_callback(const HttpRequest& request) {
    const bool secure = options_.public_url.starts_with("https://");
    const auto now = time::system_now();
    const auto expected = accounts::cookie(request.header("cookie").value_or(""), kStateCookie).value_or("");
    if (expected.empty() || query_param(request.query, "state") != expected) {
        return message(403, "Not signed in", "This sign-in was not started in this browser, or took too long.");
    }
    const auto code = query_param(request.query, "code");
    if (!code) {
        return message(403, "Not signed in", "GitHub didn't confirm the sign-in.");
    }
    const auto identity =
        accounts::identify(*options_.github, *code, options_.public_url + "/login/callback", options_.fetch);
    if (!identity) {
        term::warn(identity.error().message());
        return message(502, "Not signed in", identity.error().message());
    }
    const auto lock = lock_writes();
    const auto users_file = data_dir() / "users.toml";
    const auto links_file = data_dir() / "accounts.toml";
    auto users = owners::load_users(users_file);
    auto links = fs::exists(links_file) ? fs::read_file(links_file).and_then([&](const std::string& text) {
        return accounts::parse_links(text, links_file.string());
    })
                                        : Result<accounts::Links>{accounts::Links{}};
    if (!lock || !users || !links) {
        term::warn(!lock ? lock.error().message() : !users ? users.error().message() : links.error().message());
        return message(500, "Error", "The registry's files can't be read right now.");
    }
    const auto who = accounts::sign_in(*identity, *options_.github, now, *users, *links);
    if (!who) {
        return message(403, "No account", who.error().message());
    }
    accounts::Session session{.user = who->user, .login = identity->login, .claimable = {}, .form_token = {}};
    if (who->created) {
        // The user first: a link to nobody would lock the account out.
        auto written = fs::write_file(users_file, owners::format_users(*users)).and_then([&] {
            return fs::write_file(links_file, accounts::format_links(*links));
        });
        if (!written) {
            return message(500, "Error", written.error().message());
        }
        log("user-add", {}, who->user, web_token(session));
    }
    auto names = identity->organizations;
    names.insert(names.begin(), identity->login);
    for (auto& name : names) {
        std::ranges::transform(name, name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (is_valid_name(name)) {
            session.claimable.push_back(name);
        }
    }
    auto response = redirect("/account");
    response.headers.emplace_back("Set-Cookie", set_cookie(kSessionCookie, sessions_->start(std::move(session), now),
                                                           accounts::Sessions::kLifetime, secure));
    response.headers.emplace_back("Set-Cookie", set_cookie(kStateCookie, "", 0, secure));
    return response;
}

HttpResponse Registry::account_add_token(const HttpRequest& request, const accounts::Session& session) {
    const auto given = query_param(request.body, "name").value_or("");
    if (!is_valid_name(given) || given.size() > 64) {
        return message(400, "No token", "A token's name has letters, digits, - and _, and starts with a letter.");
    }
    auto tokens = load_tokens(options_.tokens_file);
    if (!tokens) {
        return message(500, "Error", "The server's tokens file is invalid.");
    }
    // Token names are unique in the whole registry, so the user's name is part of them.
    const auto name = session.user + "-" + given;
    if (std::ranges::contains(*tokens, name, &Token::name)) {
        return message(409, "No token", std::format("There is a token {} already; choose another name.", name));
    }
    if (std::ranges::count(*tokens, std::optional{session.user}, &Token::user) >=
        static_cast<std::ptrdiff_t>(kMaxTokens)) {
        return message(409, "No token", std::format("You have {} tokens; remove one first.", kMaxTokens));
    }
    std::vector<std::string> scopes;
    for (const auto* scope : {"publish", "yank", "owners"}) {
        if (query_param(request.body, scope)) {
            scopes.emplace_back(scope);
        }
    }
    if (scopes.empty()) {
        return message(400, "No token", "Choose at least one thing the token may do.");
    }
    const auto packages = words(query_param(request.body, "packages").value_or(""));
    const bool plain = std::ranges::all_of(packages, [](const std::string& pattern) {
        return std::ranges::all_of(pattern, [](unsigned char c) {
            return std::isalnum(c) != 0 || std::string_view{"-_/*?"}.contains(static_cast<char>(c));
        });
    });
    if (!plain) {
        return message(400, "No token", "Packages are names, or patterns such as mylib-*.");
    }
    const auto secret = generate_token();
    tokens->push_back({.name = name,
                       .sha256 = sha256_hex(secret),
                       .scopes = std::move(scopes),
                       .packages = packages,
                       .user = session.user});
    if (auto written = config::write_private_file(options_.tokens_file, format_tokens(*tokens)); !written) {
        return message(500, "Error", written.error().message());
    }
    return account_page(session, std::pair{name, secret});
}

HttpResponse Registry::account_page(const accounts::Session& session,
                                    const std::optional<std::pair<std::string, std::string>>& fresh) {
    const auto tokens = load_tokens(options_.tokens_file);
    const auto users = owners::load_users(data_dir() / "users.toml");
    const auto table = owners::load_owners(data_dir() / "owners.toml");
    const auto scopes = owners::load_scopes(data_dir() / "scopes.toml");
    if (!tokens || !users || !table || !scopes) {
        return message(500, "Error", "The registry's files can't be read right now.");
    }
    const auto form = [&](std::string_view action, const std::string& fields) {
        return std::format("<form method=\"post\" action=\"{}\"><input type=\"hidden\" name=\"form\" value=\"{}\">{}"
                           "</form>",
                           action, session.form_token, fields);
    };
    std::string body = std::format("<p>Signed in as <code>{}</code> (GitHub: {}).</p>\n{}\n", escape_html(session.user),
                                   escape_html(session.login), form("/logout", "<button>Sign out</button>"));
    if (fresh) {
        body += std::format("<h2>Your new token</h2>\n<p><code>{}</code> is shown only once. Give it to "
                            "<code>cx login</code>:</p>\n<pre><code>{}</code></pre>\n",
                            escape_html(fresh->first), escape_html(fresh->second));
    }

    body += "<h2>Packages</h2>\n";
    std::string list;
    for (const auto& name : *table | std::views::keys) {
        if (owners::owns(*table, *users, name, session.user)) {
            list += std::format("<li><a href=\"/packages/{0}/\">{0}</a></li>\n", escape_html(name));
        }
    }
    body += list.empty() ? "<p class=\"dim\">None yet: the first <code>cx publish</code> of a name makes it yours."
                           "</p>\n"
                         : "<ul>\n" + list + "</ul>\n";

    body += "<h2>Scopes</h2>\n<p>The owners of a scope publish the packages <code>scope/name</code>.</p>\n<ul>\n";
    for (const auto& scope : *scopes | std::views::keys) {
        if (owners::owns(*scopes, *users, scope, session.user)) {
            body += std::format("<li>{}</li>\n", escape_html(scope));
        }
    }
    for (const auto& scope : session.claimable) {
        if (free_scope(*scopes, scope)) {
            body += "<li>" +
                    form("/account/scopes", std::format("<input type=\"hidden\" name=\"scope\" value=\"{0}\">"
                                                        "<button>Claim {0}</button>",
                                                        escape_html(scope))) +
                    "</li>\n";
        }
    }
    body += "</ul>\n<h2>Tokens</h2>\n<div class=\"table\"><table>\n<thead><tr><th>Name</th><th>May</th>"
            "<th>Packages</th><th></th></tr></thead>\n<tbody>\n";
    for (const auto& token : *tokens) {
        if (token.user == session.user) {
            body += std::format(
                "<tr><td>{}</td><td>{}</td><td>{}</td><td>{}</td></tr>\n", escape_html(token.name),
                joined(token.scopes, "nothing"), joined(token.packages, "all of yours"),
                form("/account/tokens/remove",
                     std::format("<input type=\"hidden\" name=\"name\" value=\"{}\"><button>Remove</button>",
                                 escape_html(token.name))));
        }
    }
    body += "</tbody></table></div>\n<h3>New token</h3>\n";
    body += form("/account/tokens", "<p><label>Name <input name=\"name\" required maxlength=\"64\"></label></p>\n"
                                    "<p><label><input type=\"checkbox\" name=\"publish\" checked> publish</label> "
                                    "<label><input type=\"checkbox\" name=\"yank\" checked> yank</label> "
                                    "<label><input type=\"checkbox\" name=\"owners\"> change owners</label></p>\n"
                                    "<p><label>Only these packages (names or patterns; empty: all of yours) "
                                    "<input name=\"packages\"></label></p>\n<p><button>Create</button></p>");
    return page(200, "Your account", body + "\n");
}

} // namespace cx::registry::server

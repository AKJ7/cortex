/**
 * @file accounts.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Signing in to `cx-registry` with GitHub: settings, sessions, and who a GitHub account is here.
 *
 * With `<ROOT>/.cx-registry/github.toml`, people make their own accounts, tokens and scopes on the
 * registry's website (server_account.cpp has the pages):
 *
 *   github.toml     `client-id`, `min-account-age`, `scoped-only`, and for GitHub Enterprise `url` and `api`
 *   accounts.toml   `[github] "<GitHub's number of the account>" = "<user>"`
 *
 * A GitHub account is its number, never its name: names can be given up and taken by somebody else.
 * What GitHub's access token is needed for is done while signing in, and then it is forgotten. Sessions
 * are only in memory, as hashes, so a restart signs everybody out.
 */
#pragma once

#include "cx/fetch/http.hpp"
#include "cx/registry/owners.hpp"
#include "cx/support/error.hpp"

#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cx::registry::accounts {

/** @brief The contents of `github.toml`, and the OAuth app's secret from the environment. */
struct Settings {
    std::string client_id;
    std::string client_secret = {};
    /** How old a GitHub account must be to get a new account here, in seconds. */
    std::int64_t min_account_age = 0;
    /** Users may only start packages in a scope; names without one stay the administrator's. */
    bool scoped_only = false;
    std::string url = "https://github.com";
    std::string api = "https://api.github.com";
};

/**
 * @brief Reads `github.toml`.
 *
 * @param text The file's text
 * @param origin Names it in errors
 * @return The settings without the secret, or an error for a missing `client-id` or a malformed value
 */
Result<Settings> parse_settings(std::string_view text, std::string_view origin);

/** GitHub's number of an account -> the user it is. */
using Links = std::map<std::string, std::string, std::less<>>;

/**
 * @brief Reads `accounts.toml`.
 *
 * @param text The file's text
 * @param origin Names it in errors
 * @return The accounts, or an error for a malformed file
 */
Result<Links> parse_links(std::string_view text, std::string_view origin);

/**
 * @brief Writes `accounts.toml`, sorted.
 *
 * @param links The accounts
 * @return The file's text
 */
std::string format_links(const Links& links);

/** @brief What GitHub says about whoever signs in. */
struct Identity {
    /** GitHub's number of the account, as text. */
    std::string id;
    std::string login;
    /** When the account was made, in Unix seconds. */
    std::int64_t created = 0;
    /** The organizations the account administers. */
    std::vector<std::string> organizations = {};
};

/** Sends a request; tests pass their own. */
using Fetch = std::function<Result<http::Response>(const http::Request&)>;

/**
 * @brief Trades the code GitHub sent the browser back with for the account it belongs to.
 *
 * @param settings The OAuth app
 * @param code The code
 * @param redirect The address GitHub sent the browser to
 * @param fetch Sends the requests
 * @return The account, or an error when GitHub refuses the code or can't be reached
 */
Result<Identity> identify(const Settings& settings, const std::string& code, const std::string& redirect,
                          const Fetch& fetch);

/**
 * @brief The user name for a GitHub account: its login in lower case, with `gh-` before a digit.
 *
 * @param login GitHub's name of the account
 * @return The name
 */
std::string user_name(std::string_view login);

/** @brief What a sign-in changes. */
struct SignIn {
    std::string user;
    /** The account is new here: `users` and `links` have it now and must be written. */
    bool created = false;
};

/**
 * @brief The user a GitHub account is, made now if it is new.
 *
 * A user who exists without being linked to this account is never handed over, whatever their name.
 *
 * @param identity The GitHub account
 * @param settings The minimum age of an account
 * @param now The time, in Unix seconds
 * @param users The registry's users
 * @param links The known GitHub accounts
 * @return The user, or an error that tells the visitor why there is no account for them
 */
Result<SignIn> sign_in(const Identity& identity, const Settings& settings, std::int64_t now, owners::Users& users,
                       Links& links);

/** @brief Somebody who is signed in. */
struct Session {
    std::string user;
    std::string login;
    /** Scopes the visitor may claim: their GitHub name and organizations, in lower case. */
    std::vector<std::string> claimable;
    /** Every form sends it back, so that no other website can send one. */
    std::string form_token;
    std::int64_t expires = 0;
};

/** @brief The signed-in browsers. Every function may be called from any thread. */
class Sessions {
public:
    /** How long a session lasts, in seconds. */
    static constexpr std::int64_t kLifetime = 8 * 60 * 60;

    /**
     * @brief Starts a session.
     *
     * @param session Who it is; `form_token` and `expires` are filled in
     * @param now The time, in Unix seconds
     * @return The secret for the browser's cookie
     */
    std::string start(Session session, std::int64_t now);

    /**
     * @brief The session of a cookie.
     *
     * @param secret The cookie
     * @param now The time, in Unix seconds
     * @return The session, or nullopt if there is none (any more)
     */
    std::optional<Session> find(std::string_view secret, std::int64_t now);

    /**
     * @brief Ends a session.
     *
     * @param secret The cookie
     */
    void end(std::string_view secret);

private:
    std::mutex lock_;
    std::map<std::string, Session> sessions_ = {}; // by the secret's SHA-256
};

/**
 * @brief One cookie of a `Cookie` header.
 *
 * @param header The header's value
 * @param name The cookie
 * @return Its value, or nullopt
 */
std::optional<std::string> cookie(std::string_view header, std::string_view name);

/**
 * @brief 256 random bits from the operating system.
 *
 * @return 64 hex digits
 */
std::string random_secret();

} // namespace cx::registry::accounts

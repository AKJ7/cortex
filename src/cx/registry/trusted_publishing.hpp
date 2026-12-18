/**
 * @file trusted_publishing.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Trusted publishing: a CI job's OIDC identity traded for a short-lived publish token.
 *
 * The registry's operator says which CI identity may publish a package (`cx-registry trust add`, kept
 * in `.cx-registry/trusted-publishing.toml`). In GitHub Actions with `id-token: write`, `cx publish`
 * asks GitHub for an identity token whose audience is the registry, and posts it to
 * `POST <api>/v1/trusted-publishing/token`. `cx-registry` checks its RS256 signature with the issuer's
 * keys, its issuer, audience and times, and the `repository`, `job_workflow_ref` and `environment`
 * claims against the trust entries, then answers with a token that may publish the matching packages
 * for 15 minutes. That token lives only in the server's memory and in the `cx publish` that asked for
 * it, never on disk.
 */
#pragma once

#include "cx/formats/jwt.hpp"
#include "cx/registry/index.hpp"
#include "cx/support/error.hpp"

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cx::registry::trusted {

/** @brief GitHub Actions' OIDC issuer, the default of trust entries. */
inline constexpr std::string_view kGitHubIssuer = "https://token.actions.githubusercontent.com";

/** @brief How long an exchanged token may publish, in seconds. */
inline constexpr std::int64_t kTokenLifetime = 15 * 60;

/** @brief A CI identity that may publish a package. */
struct Entry {
    std::string package;
    std::string issuer = std::string{kGitHubIssuer};
    /** `owner/repo`, the `repository` claim. */
    std::string repository;
    /** The workflow file below `.github/workflows/`, as `job_workflow_ref` names it. */
    std::string workflow;
    /** The deployment environment the job must run in, if any. */
    std::optional<std::string> environment = std::nullopt;
};

/** @brief `.cx-registry/trusted-publishing.toml`. */
struct Settings {
    /** The `aud` identity tokens must have: this registry's name for itself, e.g. its host. */
    std::optional<std::string> audience = std::nullopt;
    /** Where an issuer's keys are read from instead of its OpenID configuration (a URL or a file). */
    std::map<std::string, std::string> jwks = {};
    std::vector<Entry> entries = {};
};

/**
 * @brief Reads the trust file.
 *
 * @param text Its text
 * @param origin Its path, for errors
 * @return The settings, or an error for invalid entries
 */
Result<Settings> parse(std::string_view text, std::string_view origin);

/**
 * @brief Writes the trust file, entries sorted.
 *
 * @param settings The settings
 * @return The text
 */
std::string format(Settings settings);

/**
 * @brief The packages a verified token may publish.
 *
 * @param token The identity token, its signature already checked
 * @param settings The trust file
 * @param now The current time, in Unix seconds
 * @return The packages, sorted; an error that says which claim didn't match when none does
 */
Result<std::vector<std::string>> match(const jwt::Token& token, const Settings& settings, std::int64_t now);

/**
 * @brief Who a token says it is, for the registry's log: `github:octo/lib release.yml (environment release)`.
 *
 * @param token The identity token
 * @return The description
 */
std::string identity(const jwt::Token& token);

/**
 * @brief Whether `cx publish` to a registry tries trusted publishing first.
 *
 * On when the registry's credential providers list `cx:trusted-publishing`, or when the CI offers an
 * identity token (`ACTIONS_ID_TOKEN_REQUEST_URL`) and no `CX_TOKEN` variable names the registry's token.
 *
 * @param registry The registry's name, nullopt for the default one
 * @return Whether to try it
 */
bool enabled(const std::optional<std::string>& registry);

/**
 * @brief Asks the CI for an identity token and trades it for a publish token at the registry.
 *
 * @param index The registry; it needs an `api`
 * @return The publish token (kept in memory only), or an error saying why there is none
 */
Result<std::string> exchange(const Index& index);

} // namespace cx::registry::trusted

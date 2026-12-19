/**
 * @file jwt.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief JSON Web Tokens signed with RS256 (RFC 7519, RFC 7515) and the JWK sets that hold their keys (RFC 7517).
 *
 * Only what trusted publishing needs: a CI provider's OIDC identity token is parsed, its signature
 * checked with the provider's RSA key, and its claims read. RSA comes from mbedTLS, which cx links
 * for TLS everywhere but on Windows; there rs256_available() is false and verifying fails.
 */
#pragma once

#include "cx/formats/json.hpp"
#include "cx/support/error.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cx::jwt {

/** @brief A parsed (not yet verified) token. */
struct Token {
    /** The header: `alg`, `kid`, ... */
    json::Value header;
    /** The claims. */
    json::Value claims;
    /** `<header>.<payload>` as sent: what the signature covers. */
    std::string signing_input;
    /** The signature's bytes. */
    std::string signature;

    /** @brief A string claim, if the token has it. */
    [[nodiscard]] std::optional<std::string> claim(std::string_view name) const;
    /** @brief An integer claim (`exp`, `nbf`, `iat`), if the token has it. */
    [[nodiscard]] std::optional<std::int64_t> number(std::string_view name) const;
};

/** @brief An RSA public key from a JWK set. */
struct Key {
    /** `kid`, matched against the token header's. */
    std::string id;
    /** The modulus and exponent, big-endian bytes. */
    std::string n;
    std::string e;
};

/**
 * @brief Decodes base64url without padding (RFC 4648 §5), as JWTs use it.
 *
 * @param text The encoded text
 * @return The bytes, or an error for characters outside the alphabet
 */
Result<std::string> base64url_decode(std::string_view text);

/**
 * @brief Encodes bytes as base64url without padding.
 *
 * @param data The bytes
 * @return The text
 */
std::string base64url_encode(std::string_view data);

/**
 * @brief Splits a compact JWT into its header, claims and signature.
 *
 * @param text `<header>.<payload>.<signature>`
 * @return The token, or an error for anything that isn't a JWT with JSON objects
 */
Result<Token> parse(std::string_view text);

/**
 * @brief The RSA signing keys of a JWK set (`{"keys": [...]}`); other key types are skipped.
 *
 * @param text The JWK set's JSON
 * @return The keys, or an error for a document that isn't a JWK set
 */
Result<std::vector<Key>> parse_jwks(std::string_view text);

/** @brief Whether this cx can check RS256 signatures (it has mbedTLS). */
bool rs256_available();

/**
 * @brief Checks a token's RS256 signature with the key its header's `kid` names.
 *
 * @param token The token
 * @param keys The issuer's keys
 * @return Nothing, or an error for another algorithm, an unknown key or a wrong signature
 */
Result<void> verify(const Token& token, const std::vector<Key>& keys);

} // namespace cx::jwt

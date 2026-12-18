/**
 * @file jwt.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief JWT parsing, JWK sets and RS256 verification through mbedTLS.
 */
#include "cx/formats/jwt.hpp"

#include "cx/formats/signing.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <format>
#include <memory>

#ifdef CX_HAVE_MBEDTLS
#include <mbedtls/md.h>
#include <mbedtls/rsa.h>
#include <mbedtls/sha256.h>
#endif

namespace cx::jwt {

namespace {

constexpr std::string_view kAlphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";

/** A JSON object from base64url text. */
Result<json::Value> object_part(std::string_view text, std::string_view what) {
    return base64url_decode(text)
        .and_then([](const std::string& bytes) { return json::parse(bytes); })
        .and_then([&](json::Value value) -> Result<json::Value> {
            if (value.as_object() == nullptr) {
                return fail("the token's {} is not a JSON object", what);
            }
            return value;
        })
        .transform_error(context(std::format("not a valid JWT {}", what)));
}

} // namespace

std::optional<std::string> Token::claim(std::string_view name) const {
    const auto* value = claims.find(name);
    if (value == nullptr || value->as_string() == nullptr) {
        return std::nullopt;
    }
    return *value->as_string();
}

std::optional<std::int64_t> Token::number(std::string_view name) const {
    const auto* value = claims.find(name);
    return value == nullptr ? std::nullopt : value->as_integer();
}

Result<std::string> base64url_decode(std::string_view text) {
    std::string standard;
    for (const char c : text) {
        if (c == '+' || c == '/' || c == '=') {
            return fail("invalid base64url text");
        }
        standard += c == '-' ? '+' : (c == '_' ? '/' : c);
    }
    if (standard.size() % 4 == 1) {
        return fail("invalid base64url text");
    }
    standard.append((4 - standard.size() % 4) % 4, '=');
    return signing::base64_decode(standard).transform(
        [](const std::vector<std::uint8_t>& bytes) { return std::string{bytes.begin(), bytes.end()}; });
}

std::string base64url_encode(std::string_view data) {
    std::string out;
    for (std::size_t i = 0; i < data.size(); i += 3) {
        std::uint32_t n = static_cast<std::uint32_t>(static_cast<unsigned char>(data[i])) << 16;
        if (i + 1 < data.size()) {
            n |= static_cast<std::uint32_t>(static_cast<unsigned char>(data[i + 1])) << 8;
        }
        if (i + 2 < data.size()) {
            n |= static_cast<unsigned char>(data[i + 2]);
        }
        out += kAlphabet[(n >> 18) & 63U];
        out += kAlphabet[(n >> 12) & 63U];
        if (i + 1 < data.size()) {
            out += kAlphabet[(n >> 6) & 63U];
        }
        if (i + 2 < data.size()) {
            out += kAlphabet[n & 63U];
        }
    }
    return out;
}

Result<Token> parse(std::string_view text) {
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r' || text.back() == ' ')) {
        text.remove_suffix(1);
    }
    const auto first = text.find('.');
    const auto second = first == std::string_view::npos ? first : text.find('.', first + 1);
    if (second == std::string_view::npos || text.find('.', second + 1) != std::string_view::npos) {
        return fail("not a JWT: expected `<header>.<payload>.<signature>`");
    }
    Token token;
    token.signing_input = std::string{text.substr(0, second)};
    auto header = object_part(text.substr(0, first), "header");
    auto claims = object_part(text.substr(first + 1, second - first - 1), "payload");
    auto signature = base64url_decode(text.substr(second + 1));
    if (!header || !claims || !signature) {
        return !header ? forward_error(header) : (!claims ? forward_error(claims) : forward_error(signature));
    }
    token.header = std::move(*header);
    token.claims = std::move(*claims);
    token.signature = std::move(*signature);
    return token;
}

Result<std::vector<Key>> parse_jwks(std::string_view text) {
    return json::parse(text).and_then([](const json::Value& doc) -> Result<std::vector<Key>> {
        const auto* keys = doc.find("keys");
        if (keys == nullptr || keys->as_array() == nullptr) {
            return fail("not a JWK set: it has no `keys` array");
        }
        std::vector<Key> out;
        for (const auto& key : *keys->as_array()) {
            const auto field = [&](std::string_view name) -> std::string {
                const auto* value = key.find(name);
                return value != nullptr && value->as_string() != nullptr ? *value->as_string() : std::string{};
            };
            if (field("kty") != "RSA" || (!field("use").empty() && field("use") != "sig")) {
                continue;
            }
            auto n = base64url_decode(field("n"));
            auto e = base64url_decode(field("e"));
            if (!n || !e || n->empty() || e->empty()) {
                return fail("the RSA key `{}` of the JWK set has no valid `n` and `e`", field("kid"));
            }
            out.push_back({.id = field("kid"), .n = std::move(*n), .e = std::move(*e)});
        }
        return out;
    });
}

bool rs256_available() {
#ifdef CX_HAVE_MBEDTLS
    return true;
#else
    return false;
#endif
}

Result<void> verify(const Token& token, const std::vector<Key>& keys) {
    const auto* alg = token.header.find("alg");
    if (alg == nullptr || alg->as_string() == nullptr || *alg->as_string() != "RS256") {
        return fail("the token is not signed with RS256");
    }
    const auto* kid = token.header.find("kid");
    const std::string id = kid != nullptr && kid->as_string() != nullptr ? *kid->as_string() : std::string{};
    const auto key = std::ranges::find_if(keys, [&](const Key& k) { return id.empty() || k.id == id; });
    if (key == keys.end()) {
        return fail("the issuer has no key `{}` for the token's signature", id);
    }
#ifdef CX_HAVE_MBEDTLS
    // The context lives on the heap (it is large) and is freed on every path.
    auto rsa = std::make_unique<mbedtls_rsa_context>();
    mbedtls_rsa_init(rsa.get());
    struct Free {
        explicit Free(mbedtls_rsa_context& c) : context(c) {}
        mbedtls_rsa_context& context;
        ~Free() { mbedtls_rsa_free(&context); }
        Free(const Free&) = delete;
        Free& operator=(const Free&) = delete;
    } const free_rsa{*rsa};
    const auto bytes = [](const std::string& s) { return reinterpret_cast<const unsigned char*>(s.data()); };
    if (mbedtls_rsa_import_raw(rsa.get(), bytes(key->n), key->n.size(), nullptr, 0, nullptr, 0, nullptr, 0,
                               bytes(key->e), key->e.size()) != 0 ||
        mbedtls_rsa_complete(rsa.get()) != 0 || mbedtls_rsa_check_pubkey(rsa.get()) != 0) {
        return fail("the issuer's key `{}` is not a valid RSA key", id);
    }
    if (token.signature.size() != mbedtls_rsa_get_len(rsa.get())) {
        return fail("the token's signature has the wrong length for the key `{}`", id);
    }
    std::array<unsigned char, 32> hash{};
    if (mbedtls_sha256(bytes(token.signing_input), token.signing_input.size(), hash.data(), 0) != 0 ||
        mbedtls_rsa_pkcs1_verify(rsa.get(), MBEDTLS_MD_SHA256, static_cast<unsigned int>(hash.size()), hash.data(),
                                 bytes(token.signature)) != 0) {
        return fail("the token's signature is not valid");
    }
    return {};
#else
    return fail("this cx can't check RS256 signatures (it is built without mbedTLS, as on Windows)");
#endif
}

} // namespace cx::jwt

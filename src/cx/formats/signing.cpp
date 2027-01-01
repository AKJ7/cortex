#include "cx/formats/signing.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <format>
#include <random>

extern "C" {
#include <monocypher-ed25519.h>
#include <monocypher.h>
}

namespace cx::signing {
namespace {

constexpr std::string_view kAlphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
constexpr std::string_view kPublicPrefix = "ed25519:";
constexpr std::string_view kSecretPrefix = "ed25519-secret:";

std::string_view trim(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) {
        s.remove_prefix(1);
    }
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) {
        s.remove_suffix(1);
    }
    return s;
}

template <std::size_t N>
Result<std::array<std::uint8_t, N>> decode_fixed(std::string_view text, std::string_view prefix,
                                                 std::string_view what) {
    text = trim(text);
    if (!text.starts_with(prefix)) {
        return fail("invalid {} `{}`: it must look like `{}<base64>`", what, text.substr(0, 20), prefix);
    }
    auto bytes = base64_decode(text.substr(prefix.size()));
    if (!bytes || bytes->size() != N) {
        return fail("invalid {}: expected {} bytes of base64 after `{}`", what, N, prefix);
    }
    std::array<std::uint8_t, N> out{};
    std::ranges::copy(*bytes, out.begin());
    return out;
}

/// Monocypher's 64-byte secret key (seed + public key) for a seed. It wipes the seed
/// it is given, so it gets a copy.
std::array<std::uint8_t, 64> expand(const SecretKey& key, std::array<std::uint8_t, 32>& public_key) {
    std::array<std::uint8_t, 64> secret{};
    auto seed = key.seed;
    crypto_ed25519_key_pair(secret.data(), public_key.data(), seed.data());
    return secret;
}

} // namespace

std::string sha512_hex(std::string_view data) {
    std::array<std::uint8_t, 64> digest{};
    crypto_sha512(digest.data(), reinterpret_cast<const std::uint8_t*>(data.data()), data.size());
    std::string out;
    for (const auto byte : digest) {
        out += std::format("{:02x}", byte);
    }
    return out;
}

std::string base64_encode(const std::uint8_t* data, std::size_t size) {
    std::string out;
    for (std::size_t i = 0; i < size; i += 3) {
        const std::uint32_t n = (std::uint32_t{data[i]} << 16) | (i + 1 < size ? std::uint32_t{data[i + 1]} << 8 : 0U) |
                                (i + 2 < size ? std::uint32_t{data[i + 2]} : 0U);
        out += kAlphabet[(n >> 18) & 63U];
        out += kAlphabet[(n >> 12) & 63U];
        out += i + 1 < size ? kAlphabet[(n >> 6) & 63U] : '=';
        out += i + 2 < size ? kAlphabet[n & 63U] : '=';
    }
    return out;
}

Result<std::vector<std::uint8_t>> base64_decode(std::string_view text) {
    std::vector<std::uint8_t> out;
    std::uint32_t buffer = 0;
    int bits = 0;
    std::size_t padding = 0;
    for (char c : text) {
        if (c == '=') {
            ++padding;
            continue;
        }
        const auto pos = kAlphabet.find(c);
        if (pos == std::string_view::npos || padding > 0) {
            return fail("invalid base64");
        }
        buffer = (buffer << 6) | static_cast<std::uint32_t>(pos);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<std::uint8_t>((buffer >> bits) & 0xFFU));
        }
    }
    if (padding > 2 || (text.size() % 4) != 0) {
        return fail("invalid base64");
    }
    return out;
}

Result<PublicKey> parse_public_key(std::string_view text) {
    return decode_fixed<32>(text, kPublicPrefix, "public key").transform([](auto bytes) { return PublicKey{bytes}; });
}

std::string format_public_key(const PublicKey& key) {
    return std::string{kPublicPrefix} + base64_encode(key.bytes.data(), key.bytes.size());
}

Result<SecretKey> parse_secret_key(std::string_view text) {
    return decode_fixed<32>(text, kSecretPrefix, "secret key").transform([](auto bytes) { return SecretKey{bytes}; });
}

std::string format_secret_key(const SecretKey& key) {
    return std::string{kSecretPrefix} + base64_encode(key.seed.data(), key.seed.size());
}

SecretKey generate() {
    // std::random_device draws from the OS (getrandom, /dev/urandom, or BCryptGenRandom
    // through rand_s on Windows).
    std::random_device device;
    SecretKey key;
    for (std::size_t i = 0; i < key.seed.size(); i += 4) {
        const auto word = device();
        for (std::size_t k = 0; k < 4 && i + k < key.seed.size(); ++k) {
            key.seed[i + k] = static_cast<std::uint8_t>((word >> (8 * k)) & 0xFFU);
        }
    }
    return key;
}

PublicKey public_key(const SecretKey& key) {
    PublicKey out;
    auto secret = expand(key, out.bytes);
    crypto_wipe(secret.data(), secret.size());
    return out;
}

std::string sign(std::string_view message, const SecretKey& key) {
    std::array<std::uint8_t, 32> public_bytes{};
    auto secret = expand(key, public_bytes);
    std::array<std::uint8_t, 64> signature{};
    crypto_ed25519_sign(signature.data(), secret.data(), reinterpret_cast<const std::uint8_t*>(message.data()),
                        message.size());
    crypto_wipe(secret.data(), secret.size());
    return std::string{kPublicPrefix} + base64_encode(signature.data(), signature.size()) + "\n";
}

Result<void> verify(std::string_view message, std::string_view signature_file, const std::vector<PublicKey>& keys,
                    std::string_view what) {
    std::size_t start = 0;
    while (start <= signature_file.size()) {
        auto end = signature_file.find('\n', start);
        if (end == std::string_view::npos) {
            end = signature_file.size();
        }
        const auto line = trim(signature_file.substr(start, end - start));
        start = end + 1;
        if (line.empty()) {
            continue;
        }
        auto signature = decode_fixed<64>(line, kPublicPrefix, "signature");
        if (!signature) {
            continue;
        }
        for (const auto& key : keys) {
            if (crypto_ed25519_check(signature->data(), key.bytes.data(),
                                     reinterpret_cast<const std::uint8_t*>(message.data()), message.size()) == 0) {
                return {};
            }
        }
    }
    return fail("the signature of `{}` doesn't match any trusted key: the index may have been tampered with, or "
                "the registry rotated its keys without telling cx (see `registries.<name>.keys`)",
                what);
}

} // namespace cx::signing

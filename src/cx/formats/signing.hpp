#pragma once

// Ed25519 signatures for registry indexes, through Monocypher's
// RFC 8032 implementation. cx never implements cryptography itself.
//
//   public key:   "ed25519:<base64 of 32 bytes>"         (in config.toml `keys`)
//   secret key:   "ed25519-secret:<base64 of the 32-byte seed>"  (a file, mode 0600)
//   signature:    "ed25519:<base64 of 64 bytes>"         (one per line in `<file>.sig`)

#include "cx/support/error.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace cx::signing {

struct PublicKey {
    std::array<std::uint8_t, 32> bytes{};
    bool operator==(const PublicKey&) const = default;
};

struct SecretKey {
    std::array<std::uint8_t, 32> seed{};
};

Result<PublicKey> parse_public_key(std::string_view text);
std::string format_public_key(const PublicKey& key);

Result<SecretKey> parse_secret_key(std::string_view text);
std::string format_secret_key(const SecretKey& key);

/// A new key from the operating system's random number generator.
SecretKey generate();
PublicKey public_key(const SecretKey& key);

/// The text of a `.sig` file for `message`.
std::string sign(std::string_view message, const SecretKey& key);

/// Checks that some line of `signature_file` is a valid signature of `message` by one
/// of `keys`. `what` names the signed file in errors.
Result<void> verify(std::string_view message, std::string_view signature_file, const std::vector<PublicKey>& keys,
                    std::string_view what);

/**
 * @brief SHA-512 of `data` as 128 lowercase hex characters (vcpkg ports pin archives with it).
 *
 * @param data The bytes to hash
 * @return The digest in hex
 */
std::string sha512_hex(std::string_view data);

std::string base64_encode(const std::uint8_t* data, std::size_t size);
Result<std::vector<std::uint8_t>> base64_decode(std::string_view text);

} // namespace cx::signing

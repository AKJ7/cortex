/**
 * @file sha256.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief SHA-256 (FIPS 180-4), at once or incrementally, for archive checksums.
 */
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace cx {

/**
 * @brief SHA-256 of `data` as 64 lowercase hex characters (FIPS 180-4).
 *
 * @param data The bytes to hash
 * @return The digest in hex
 */
std::string sha256_hex(std::string_view data);

/**
 * @brief An incremental SHA-256, for data that never is in memory at once (downloads streamed to disk).
 */
class Sha256 {
public:
    /**
     * @brief Adds bytes to the hashed data.
     *
     * @param data The next bytes
     */
    void update(std::string_view data);

    /**
     * @brief Finishes the hash; the object must not be updated afterwards.
     *
     * @return The digest of everything added, as 64 lowercase hex characters
     */
    std::string hex();

private:
    std::array<std::uint32_t, 8> state_{0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                                        0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    std::array<unsigned char, 64> buffer_{};
    std::size_t buffered_ = 0;
    std::uint64_t length_ = 0;
};

} // namespace cx

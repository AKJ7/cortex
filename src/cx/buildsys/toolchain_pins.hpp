/**
 * @file toolchain_pins.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief The toolchains the cx project builds: their signing keys, and the releases cx can download.
 *
 * `toolchains/release.py pin` writes the table between the two markers from a release's
 * `toolchains.toml`. The keys are edited by hand: a new one is listed here for a cx release before
 * anything is signed with it, so every cx that sees its signatures knows it.
 */
#pragma once

#include <array>
#include <string_view>

namespace cx::compilers {

/**
 * @brief The public keys that sign the toolchains the cx project builds (GCC, sysroots).
 *
 * Comma-separated `ed25519:<base64>` keys; empty until the project publishes such releases.
 */
inline constexpr std::string_view kToolchainKeys = "";

/** @brief One archive of a toolchain release: a GCC, or a sysroot when `kind` says so. */
struct ProjectPin {
    /** "gcc" or "sysroot". */
    std::string_view kind;
    std::string_view version;
    /** A `provision::host_platform()` name, or "any" for a sysroot. */
    std::string_view platform;
    /** The triple it is for ("" for a native compiler). */
    std::string_view target;
    std::string_view min_glibc;
    std::string_view url;
    std::string_view sha256;
    std::string_view signature;
};

// clang-format off
// toolchains/release.py: begin
inline constexpr std::array<ProjectPin, 0> kProjectPins{};
// toolchains/release.py: end
// clang-format on

} // namespace cx::compilers

/**
 * @file binary.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Prebuilt binaries in a registry (`[[version.binary]]`): choosing one for this machine and unpacking it.
 *
 * A publisher's `cx dist` archives, listed in the index entry with their checksums, so a signed index
 * makes them as trusted as the source archive. `cx install` and `cx x` use them instead of building,
 * when one fits the machine and nothing but the defaults (features, profile) was asked for.
 */
#pragma once

#include "cx/registry/index.hpp"
#include "cx/support/error.hpp"

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cx::registry {

/** @brief The machine a binary must run on. */
struct Machine {
    /** cx's platform name (`linux-x86_64`), empty where cx has none. */
    std::string platform;
    /** `x86_64`, `aarch64`, ... */
    std::string arch;
    /** `linux`, `macos`, `windows`, ... */
    std::string os;
};

/**
 * @brief The machine cx runs on.
 *
 * @return Its platform name, architecture and operating system
 */
Machine this_machine();

/**
 * @brief The binary for a machine: one for its platform, else one for a target triple that runs on it
 *        (on Linux, a statically linked `musl` one first).
 *
 * @param binaries The entry's `[[version.binary]]` list
 * @param machine The machine
 * @return The binary, or nullopt when none fits
 */
std::optional<IndexBinary> pick_binary(const std::vector<IndexBinary>& binaries, const Machine& machine);

/**
 * @brief Downloads (or copies) a binary archive, checks its checksum and unpacks it into `dir`.
 *
 * @param index The registry, which resolves a relative `url` and sends its token only to its own host
 * @param binary The binary
 * @param dir Where to unpack it (replaced)
 * @return The programs `bins` names, found below a `bin/` directory of the archive (else anywhere in it),
 *         or an error for a checksum mismatch or a program that isn't there
 */
Result<std::vector<std::filesystem::path>> unpack_binary(const Index& index, const IndexBinary& binary,
                                                         const std::filesystem::path& dir);

} // namespace cx::registry

/**
 * @file default_registry.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief The registry cx uses when nobody configured one: the public index, and the keys that sign it.
 *
 * The index's repository is https://github.com/AKJ7/cx-index. The URL is in the `cx.lock` of every project
 * that uses it, so changing it needs a redirect from the old one. Never set the URL without the keys:
 * `Config::keys` hands them out only for this URL, and a project without any configuration relies on them.
 */
#pragma once

#include <string_view>

namespace cx::config {

/** The public index's URL (`https://...`). */
inline constexpr std::string_view kDefaultRegistryUrl = "https://akj7.github.io/cx-index";

/** The public keys its files are signed with: comma-separated `ed25519:<base64>`. */
inline constexpr std::string_view kDefaultRegistryKeys = "ed25519:nnZOxWRfPEttk0VVV8eV+Fb4K/Pa4vzSanLDwFB7NSc=";

} // namespace cx::config

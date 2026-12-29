/**
 * @file default_registry.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief The registry cx uses when nobody configured one: the public index, and the keys that sign it.
 *
 * Both are empty until the public index is launched; until then a missing registry is an error that says
 * how to configure one. Never set the URL without the keys: `Config::keys` hands them out only for this
 * URL, and a project without any configuration relies on them.
 */
#pragma once

#include <string_view>

namespace cx::config {

/** The public index's URL (`https://...`). */
inline constexpr std::string_view kDefaultRegistryUrl = "";

/** The public keys its files are signed with: comma-separated `ed25519:<base64>`. */
inline constexpr std::string_view kDefaultRegistryKeys = "";

} // namespace cx::config

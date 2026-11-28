#pragma once

// The operating system's credential store, for the `cx:keychain` credential provider
// (roadmap 19): the login keychain on macOS (through `security`), the Secret Service
// on Linux and other Unix systems (through `secret-tool`, from libsecret), and the
// Credential Manager on Windows. Entries are named after the registry: service `cx`,
// account `<registry name>`.

#include "cx/support/error.hpp"

#include <optional>
#include <string>
#include <string_view>

namespace cx::keychain {

/// The stored token of a registry, or nullopt if there is none.
Result<std::optional<std::string>> get(std::string_view registry);

/// Stores (or replaces) a registry's token.
Result<void> store(std::string_view registry, std::string_view token);

/// Removes a registry's token. False if there was none.
Result<bool> erase(std::string_view registry);

} // namespace cx::keychain

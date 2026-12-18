#pragma once

// Credential providers: where registry tokens come from when no
// `CX_TOKEN` / `CX_TOKEN_<NAME>` environment variable sets one.
//
//   cx:token                       credentials.toml (the default)
//   cx:keychain                    the OS credential store (keychain.hpp)
//   cx:token-from-stdout <CMD...>  runs CMD; its output is the token (read-only)
//   cx:trusted-publishing          `cx publish` from CI trades the CI's OIDC identity for a short-lived
//                                  token (trusted_publishing.hpp); it gives no token to anything else
//   <CMD...>                       a helper speaking the protocol below
//
// A helper is run with one request on stdin, as `key=value` lines:
//
//   action=get|store|erase
//   registry=<name>
//   index-url=<url>
//   token=<token>          (store only)
//
// For `get` it prints `token=<token>`, or nothing if it has no token. A non-zero exit
// is an error. Its stdout is captured, never shown; its stderr goes to the terminal.

#include "cx/support/error.hpp"

#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cx::credential {

/// A provider as configured: a built-in name or a command line.
using Provider = std::vector<std::string>;

/// "my-helper --flag" -> {"my-helper", "--flag"} (split at spaces; for arguments with
/// spaces, configure the provider as an array).
Provider parse(std::string_view text);

/// Renders a provider for messages.
std::string describe(const Provider& provider);

/// Checks a configured provider: not empty, and built-ins spelled right.
Result<void> check(const Provider& provider, std::string_view where);

struct Request {
    std::string registry;  // the registry's name ("default" for the default registry)
    std::string index_url; // its index URL, if known
};

/// What a helper gets on stdin.
std::string protocol_input(std::string_view action, const Request& request, std::string_view token = {});

/// A helper's answer to `get`: `token=...` (or, for `cx:token-from-stdout`, the whole
/// first line) or nothing.
std::optional<std::string> parse_token(std::string_view output, bool raw);

/// The token a provider has for a registry, or nullopt if it has none. `stored` are the
/// tokens of credentials.toml, which `cx:token` answers from.
Result<std::optional<std::string>> get(const Provider& provider, const Request& request,
                                       const std::map<std::string, std::string, std::less<>>& stored);

/// Stores a token (`cx login`).
Result<void> store(const Provider& provider, const Request& request, std::string_view token);

/// Removes a token (`cx logout`). False if the provider had none.
Result<bool> erase(const Provider& provider, const Request& request);

/// Where `store` and `erase` keep a provider's token, for status messages.
std::string location(const Provider& provider);

} // namespace cx::credential

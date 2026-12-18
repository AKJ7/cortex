#include "cx/config/credential.hpp"

#include "cx/config/config.hpp"
#include "cx/config/keychain.hpp"
#include "cx/formats/toml.hpp"
#include "cx/project/manifest_edit.hpp"
#include "cx/support/fs.hpp"
#include "cx/support/process.hpp"

#include <ranges>

namespace cx::credential {
namespace {

using std::filesystem::path;

constexpr std::string_view kToken = "cx:token";
constexpr std::string_view kKeychain = "cx:keychain";
constexpr std::string_view kFromStdout = "cx:token-from-stdout";
constexpr std::string_view kTrusted = "cx:trusted-publishing";

Result<path> credentials_file() {
    return config::user_dir().transform([](const path& dir) { return dir / "credentials.toml"; });
}

std::string section_of(const Request& request) { return "registries." + toml::format_key(request.registry); }

/// Runs an external provider with `input` on stdin, and returns what it printed.
Result<std::string> run_helper(const Provider& provider, const std::string& input, std::string_view action,
                               const Request& request) {
    return process::run(provider, {.capture_stdout = true, .input = input})
        .transform_error([&](const Error& e) {
            return Error{std::format("credential provider `{}` for registry `{}`: {}", describe(provider),
                                     request.registry, e.message())};
        })
        .and_then([&](const process::Output& out) -> Result<std::string> {
            if (!out.ok()) {
                return fail("credential provider `{}` failed to {} the token of registry `{}` (exit code {})",
                            describe(provider), action, request.registry, out.exit_code);
            }
            return out.stdout_text;
        });
}

} // namespace

Provider parse(std::string_view text) {
    Provider out;
    for (auto part : text | std::views::split(' ')) {
        if (!std::ranges::empty(part)) {
            out.emplace_back(part.begin(), part.end());
        }
    }
    return out;
}

std::string describe(const Provider& provider) {
    std::string out;
    for (const auto& part : provider) {
        out += (out.empty() ? "" : " ") + part;
    }
    return out;
}

Result<void> check(const Provider& provider, std::string_view where) {
    if (provider.empty()) {
        return fail("`{}`: a credential provider can't be empty; use \"cx:token\", \"cx:keychain\", "
                    "\"cx:token-from-stdout <COMMAND>\" or a helper program",
                    where);
    }
    const auto& first = provider.front();
    if (first.starts_with("cx:")) {
        if (first != kToken && first != kKeychain && first != kFromStdout && first != kTrusted) {
            return fail("`{}`: unknown built-in credential provider `{}` (expected `cx:token`, `cx:keychain`, "
                        "`cx:token-from-stdout` or `cx:trusted-publishing`)",
                        where, first);
        }
        if (first == kFromStdout && provider.size() < 2) {
            return fail("`{}`: `cx:token-from-stdout` needs the command to run, e.g. "
                        "\"cx:token-from-stdout op read op://dev/registry/token\"",
                        where);
        }
        if (first != kFromStdout && provider.size() > 1) {
            return fail("`{}`: `{}` takes no arguments", where, first);
        }
    }
    return {};
}

std::string protocol_input(std::string_view action, const Request& request, std::string_view token) {
    auto out = std::format("action={}\nregistry={}\nindex-url={}\n", action, request.registry, request.index_url);
    if (!token.empty()) {
        out += std::format("token={}\n", token);
    }
    return out;
}

std::optional<std::string> parse_token(std::string_view output, bool raw) {
    for (auto part : output | std::views::split('\n')) {
        std::string_view line{part.begin(), part.end()};
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) {
            line.remove_suffix(1);
        }
        if (raw) {
            if (line.empty()) {
                continue;
            }
            return std::string{line};
        }
        if (line.starts_with("token=") && line.size() > 6) {
            return std::string{line.substr(6)};
        }
    }
    return std::nullopt;
}

Result<std::optional<std::string>> get(const Provider& provider, const Request& request,
                                       const std::map<std::string, std::string, std::less<>>& stored) {
    const auto& first = provider.front();
    if (first == kToken) {
        auto it = stored.find(request.registry);
        return it == stored.end() ? std::optional<std::string>{} : std::optional{it->second};
    }
    if (first == kKeychain) {
        return keychain::get(request.registry);
    }
    if (first == kTrusted) {
        // Only `cx publish` exchanges a CI identity for a token (trusted_publishing.hpp); nothing else gets one.
        return std::optional<std::string>{};
    }
    if (first == kFromStdout) {
        const Provider command{provider.begin() + 1, provider.end()};
        return process::run(command, {.capture_stdout = true})
            .and_then([&](const process::Output& out) -> Result<std::optional<std::string>> {
                if (!out.ok()) {
                    return fail("`{}` (the credential provider of registry `{}`) failed with exit code {}",
                                describe(command), request.registry, out.exit_code);
                }
                return parse_token(out.stdout_text, true);
            });
    }
    return run_helper(provider, protocol_input("get", request), "read", request)
        .transform([](const std::string& out) { return parse_token(out, false); });
}

Result<void> store(const Provider& provider, const Request& request, std::string_view token) {
    const auto& first = provider.front();
    if (first == kToken) {
        return credentials_file().and_then([&](const path& file) {
            const auto original = fs::exists(file) ? fs::read_file(file) : Result<std::string>{""};
            return original
                .and_then([&](const std::string& current) {
                    return upsert_entry(current, section_of(request), "token", toml::quote(std::string{token}));
                })
                .and_then([&](const std::string& updated) { return config::write_private_file(file, updated); });
        });
    }
    if (first == kKeychain) {
        return keychain::store(request.registry, token);
    }
    if (first == kTrusted) {
        return fail("registry `{}` uses trusted publishing, whose tokens are never stored; for `cx login`, put "
                    "another provider first in its `credential-provider` list",
                    request.registry);
    }
    if (first == kFromStdout) {
        return fail("registry `{}` reads its token from `{}`, which can't store one; store it there yourself",
                    request.registry, describe(Provider(provider.begin() + 1, provider.end())));
    }
    return run_helper(provider, protocol_input("store", request, token), "store", request).transform([](auto&&) {});
}

Result<bool> erase(const Provider& provider, const Request& request) {
    const auto& first = provider.front();
    if (first == kToken) {
        return credentials_file().and_then([&](const path& file) -> Result<bool> {
            auto original = fs::exists(file) ? fs::read_file(file) : Result<std::string>{""};
            if (!original) {
                return forward_error(original);
            }
            auto updated = remove_entry(*original, section_of(request), "token");
            if (!updated) {
                return false;
            }
            return config::write_private_file(file, *updated).transform([] { return true; });
        });
    }
    if (first == kKeychain) {
        return keychain::erase(request.registry);
    }
    if (first == kTrusted) {
        return false;
    }
    if (first == kFromStdout) {
        return fail("registry `{}` reads its token from `{}`, which can't remove it; remove it there yourself",
                    request.registry, describe(Provider(provider.begin() + 1, provider.end())));
    }
    return run_helper(provider, protocol_input("erase", request), "remove", request).transform([](auto&&) {
        return true;
    });
}

std::string location(const Provider& provider) {
    const auto& first = provider.front();
    if (first == kToken) {
        auto file = credentials_file();
        return file ? std::format("`{}`", file->string()) : std::string{"credentials.toml"};
    }
    if (first == kKeychain) {
#if defined(_WIN32)
        return "the Windows Credential Manager";
#elif defined(__APPLE__)
        return "the macOS keychain";
#else
        return "the Secret Service";
#endif
    }
    return std::format("credential provider `{}`", describe(provider));
}

} // namespace cx::credential

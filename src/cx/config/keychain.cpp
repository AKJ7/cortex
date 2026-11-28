#include "cx/config/keychain.hpp"

#ifdef _WIN32

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <wincred.h>
#ifdef _MSC_VER
#pragma comment(lib, "advapi32.lib")
#endif

#include <vector>

#else

#include "cx/support/process.hpp"

#endif

namespace cx::keychain {

#ifndef _WIN32
namespace {

std::string trim_newlines(std::string text) {
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) {
        text.pop_back();
    }
    return text;
}

} // namespace
#endif

#ifdef _WIN32

namespace {

std::wstring target_name(std::string_view registry) {
    const std::string name = "cx:registry:" + std::string{registry};
    std::wstring out;
    for (char c : name) {
        out += static_cast<wchar_t>(static_cast<unsigned char>(c)); // registry names are ASCII
    }
    return out;
}

} // namespace

Result<std::optional<std::string>> get(std::string_view registry) {
    PCREDENTIALW credential = nullptr;
    const auto name = target_name(registry);
    if (::CredReadW(name.c_str(), CRED_TYPE_GENERIC, 0, &credential) == 0) {
        if (::GetLastError() == ERROR_NOT_FOUND) {
            return std::optional<std::string>{};
        }
        return fail("could not read registry `{}`'s token from the Windows Credential Manager (error {})", registry,
                    ::GetLastError());
    }
    std::string token{reinterpret_cast<const char*>(credential->CredentialBlob), credential->CredentialBlobSize};
    ::CredFree(credential);
    return std::optional{std::move(token)};
}

Result<void> store(std::string_view registry, std::string_view token) {
    auto name = target_name(registry);
    std::wstring user = L"cx";
    std::vector<BYTE> blob(token.begin(), token.end());
    CREDENTIALW credential{};
    credential.Type = CRED_TYPE_GENERIC;
    credential.TargetName = name.data();
    credential.CredentialBlobSize = static_cast<DWORD>(blob.size());
    credential.CredentialBlob = blob.data();
    credential.Persist = CRED_PERSIST_LOCAL_MACHINE;
    credential.UserName = user.data();
    if (::CredWriteW(&credential, 0) == 0) {
        return fail("could not store registry `{}`'s token in the Windows Credential Manager (error {})", registry,
                    ::GetLastError());
    }
    return {};
}

Result<bool> erase(std::string_view registry) {
    const auto name = target_name(registry);
    if (::CredDeleteW(name.c_str(), CRED_TYPE_GENERIC, 0) == 0) {
        if (::GetLastError() == ERROR_NOT_FOUND) {
            return false;
        }
        return fail("could not remove registry `{}`'s token from the Windows Credential Manager (error {})",
                    registry, ::GetLastError());
    }
    return true;
}

#elif defined(__APPLE__)

namespace {

constexpr int kNotFound = 44; // `security`'s exit code for a missing item

Result<process::Output> security(const std::vector<std::string>& args, std::optional<std::string> input = {}) {
    std::vector<std::string> argv{"security"};
    argv.insert(argv.end(), args.begin(), args.end());
    return process::run(argv, {.capture_stdout = true, .silence_stderr = true, .input = std::move(input)});
}

} // namespace

Result<std::optional<std::string>> get(std::string_view registry) {
    return security({"find-generic-password", "-s", "cx", "-a", std::string{registry}, "-w"})
        .and_then([&](const process::Output& out) -> Result<std::optional<std::string>> {
            if (out.exit_code == kNotFound) {
                return std::optional<std::string>{};
            }
            if (!out.ok()) {
                return fail("`security find-generic-password` failed (exit {}) for registry `{}`", out.exit_code,
                            registry);
            }
            return std::optional{trim_newlines(out.stdout_text)};
        });
}

Result<void> store(std::string_view registry, std::string_view token) {
    if (token.find_first_of("\"\\\n\r") != std::string_view::npos) {
        return fail("the keychain provider can't store a token containing quotes, backslashes or line breaks");
    }
    // Through `security -i`, so the token is read from stdin and never in a command line.
    const auto command =
        std::format("add-generic-password -U -s cx -a {} -l \"cx registry {}\" -w \"{}\"\n", registry, registry, token);
    return security({"-i"}, command).and_then([&](const process::Output& out) -> Result<void> {
        if (!out.ok() || out.stdout_text.find("rror") != std::string::npos) {
            return fail("could not store registry `{}`'s token in the macOS keychain", registry);
        }
        return {};
    });
}

Result<bool> erase(std::string_view registry) {
    return security({"delete-generic-password", "-s", "cx", "-a", std::string{registry}})
        .and_then([&](const process::Output& out) -> Result<bool> {
            if (out.exit_code == kNotFound) {
                return false;
            }
            if (!out.ok()) {
                return fail("`security delete-generic-password` failed (exit {}) for registry `{}`", out.exit_code,
                            registry);
            }
            return true;
        });
}

#else

namespace {

Result<process::Output> secret_tool(const std::vector<std::string>& args, std::optional<std::string> input = {}) {
    if (!process::find_program("secret-tool")) {
        return fail("the `cx:keychain` credential provider needs `secret-tool` (from libsecret, e.g. the "
                    "`libsecret-tools` package) and a running Secret Service such as GNOME Keyring or KWallet");
    }
    std::vector<std::string> argv{"secret-tool"};
    argv.insert(argv.end(), args.begin(), args.end());
    return process::run(argv, {.capture_stdout = true, .silence_stderr = true, .input = std::move(input)});
}

} // namespace

Result<std::optional<std::string>> get(std::string_view registry) {
    return secret_tool({"lookup", "service", "cx", "registry", std::string{registry}})
        .transform([](const process::Output& out) -> std::optional<std::string> {
            // secret-tool exits with 1 both when nothing is stored and on errors.
            auto token = trim_newlines(out.stdout_text);
            if (!out.ok() || token.empty()) {
                return std::nullopt;
            }
            return token;
        });
}

Result<void> store(std::string_view registry, std::string_view token) {
    return secret_tool({"store", "--label", std::format("cx registry {}", registry), "service", "cx", "registry",
                        std::string{registry}},
                       std::string{token})
        .and_then([&](const process::Output& out) -> Result<void> {
            if (!out.ok()) {
                return fail("`secret-tool store` failed (exit {}) for registry `{}`; is a Secret Service running?",
                            out.exit_code, registry);
            }
            return {};
        });
}

Result<bool> erase(std::string_view registry) {
    return get(registry).and_then([&](const std::optional<std::string>& existing) -> Result<bool> {
        if (!existing) {
            return false;
        }
        return secret_tool({"clear", "service", "cx", "registry", std::string{registry}})
            .transform([](const process::Output& out) { return out.ok(); });
    });
}

#endif

} // namespace cx::keychain

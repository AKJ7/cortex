/**
 * @file config.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief cx's configuration files and credentials.
 *
 * The files:
 *
 *   $XDG_CONFIG_HOME/cx/config.toml       personal defaults (the "user" file)
 *   <project>/.cx/config.toml             found by walking up from the current directory
 *   $XDG_CONFIG_HOME/cx/credentials.toml  registry tokens only, mode 0600
 *
 * Precedence, highest first: command-line flags, environment variables, the
 * project file, the user file. Environment variables are read when a setting is
 * asked for, so the accessors below already apply them; flags are applied by the
 * caller.
 */
#pragma once

#include "cx/formats/limits.hpp"
#include "cx/formats/toml.hpp"
#include "cx/project/manifest.hpp"
#include "cx/support/error.hpp"

#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cx::config {

/// One setting from a configuration file, and the file it came from.
struct Entry {
    toml::Value value;
    std::string origin; // e.g. "project config `/x/.cx/config.toml`"
};

/// A configuration file to merge, parsed.
struct Layer {
    std::string origin;
    toml::Table table;
    /// Relative registry paths in the file are relative to this directory (the
    /// project root for `.cx/config.toml`).
    std::filesystem::path base = {};
    /** The file it was read from; empty for one made in memory. */
    std::filesystem::path file = {};
    /** The file's text, for errors that show it; empty for credentials, which are never shown. */
    std::string text = {};
};

/** @brief A registry's mirror: where its index and archives are downloaded from. */
struct Mirror {
    /** The mirror's URL: https://, http://, file:// or a directory. */
    std::string url;
    /** Whether archives come from the mirror too (`mirror-archives`, default true). */
    bool archives = true;
    /** Where `url` was set, for `cx config get`. */
    std::string origin;
};

struct Config {
    /** The configuration files read, lowest precedence first (the user's, then the project's). */
    std::vector<std::filesystem::path> files = {};
    /// Settings by dotted key: `registries.<name>`, `net.offline`, `net.retries`,
    /// `build.jobs`, `term.color`. Later layers have already replaced earlier ones.
    std::map<std::string, Entry, std::less<>> entries;
    /// `[toolchain]` and `[target.<triple>]`, merged field by field over the files.
    ToolchainSpec toolchain;
    std::map<std::string, PlatformSpec, std::less<>> platforms;
    /// Registry name -> trusted index signing keys ("ed25519:<base64>"), from
    /// `[registries.<name>] keys = [...]`.
    std::map<std::string, std::vector<std::string>, std::less<>> registry_keys;
    /// Registry name -> token, from credentials.toml.
    std::map<std::string, std::string, std::less<>> tokens;
    std::string credentials_origin;
    /// `[registries.<name>] credential-provider`: the one provider of that registry.
    std::map<std::string, std::vector<std::string>, std::less<>> credential_providers;
    /// `[registry] global-credential-providers`: tried in order for the other registries.
    std::vector<std::vector<std::string>> global_credential_providers;
    /** `[registries.<name>] mirror` from the files, by registry name. */
    std::map<std::string, Entry, std::less<>> mirror_urls;
    /** `[registries.<name>] mirror-archives` from the files, by registry name. */
    std::map<std::string, bool, std::less<>> mirror_archives;
    /** `[registries.<name>] signed-list` from the files, by registry name. */
    std::map<std::string, bool, std::less<>> signed_lists;
    /** `[registries.<name>] mirror-credential-provider`: the only provider asked for the mirror's token. */
    std::map<std::string, std::vector<std::string>, std::less<>> mirror_credential_providers;
    /// Tokens the providers returned during this run, by registry name.
    mutable std::map<std::string, std::optional<std::string>, std::less<>> provider_tokens;

    [[nodiscard]] const Entry* find(std::string_view key) const;

    /// The index URL of a registry (nullopt: the default one). `$CX_REGISTRY` /
    /// `$CX_REGISTRY_<NAME>` win over `registries.<name>` in the files.
    [[nodiscard]] Result<std::string> registry_url(const std::optional<std::string>& name) const;
    /**
     * @brief Whether the default registry is the public index built into cx, because nobody configured another.
     *
     * @return True when `registry_url(std::nullopt)` is the built-in URL
     */
    [[nodiscard]] bool uses_public_index() const;
    /// The token for a registry: `$CX_TOKEN` / `$CX_TOKEN_<NAME>`, then the registry's
    /// credential providers (default: credentials.toml). Providers run at most once per run.
    [[nodiscard]] Result<std::optional<std::string>> token(const std::optional<std::string>& name) const;
    /**
     * @brief A registry's mirror, if it has one.
     *
     * `$CX_REGISTRY_MIRROR` / `$CX_REGISTRY_MIRROR_<NAME>` win over `mirror` in the files.
     *
     * @param name The registry (nullopt: the default one)
     * @return The mirror, or nullopt
     */
    [[nodiscard]] std::optional<Mirror> mirror(const std::optional<std::string>& name) const;
    /**
     * @brief The token for a registry's mirror, from its `mirror-credential-provider` only.
     *
     * The registry's own token is never sent to its mirror.
     *
     * @param name The registry (nullopt: the default one)
     * @return The token, nullopt without a provider or when it has none, or the provider's error
     */
    [[nodiscard]] Result<std::optional<std::string>> mirror_token(const std::optional<std::string>& name) const;
    /// The credential providers of a registry, in the order they are asked.
    [[nodiscard]] std::vector<std::vector<std::string>> providers(const std::optional<std::string>& name) const;

    /// `net.offline`, with `$CX_OFFLINE` applied. nullopt when neither is set.
    [[nodiscard]] std::optional<bool> offline() const;
    /**
     * @brief `archive.*`: what unpacking a package, prebuilt binary or artifact may use.
     *
     * @return The limits, with the defaults for keys that aren't set
     */
    [[nodiscard]] archive::Limits archive_limits() const;
    /// `net.retries`: how often a failed request is retried (default 2).
    [[nodiscard]] unsigned retries() const;
    /// `build.jobs`, if set.
    [[nodiscard]] std::optional<unsigned> jobs() const;
    /// `build.compiler-cache` (or `$CX_COMPILER_CACHE`): "auto" (default), "ccache",
    /// "sccache", "none", or a program to use as the compiler launcher.
    [[nodiscard]] std::string compiler_cache() const;
    /// `build.compile-commands` (or `$CX_BUILD_COMPILE_COMMANDS`): where editors find
    /// `compile_commands.json`: "root" (default), "none", or a directory
    /// relative to the project root.
    [[nodiscard]] std::string compile_commands() const;
    /**
     * @brief `build.backend` (or `$CX_BUILD_BACKEND`), and where it comes from.
     *
     * @return The value ("cmake", "ninja" or "auto") and its origin, or nullopt when neither sets it
     */
    [[nodiscard]] std::optional<std::pair<std::string, std::string>> build_backend() const;

    /**
     * @brief `build.module-scan` (or `$CX_MODULE_SCAN`), and where it comes from.
     *
     * @return The value and its origin, or nullopt when neither sets it
     */
    [[nodiscard]] std::optional<std::pair<std::string, std::string>> module_scan() const;
    /// `build.artifact-cache` (or `$CX_ARTIFACT_CACHE`): reuse built dependencies.
    [[nodiscard]] bool artifact_cache() const;
    /// `build.artifact-store` (or `$CX_ARTIFACT_STORE`): the remote artifact store.
    [[nodiscard]] std::optional<std::string> artifact_store() const;
    /// `build.artifact-store-write` (or `$CX_ARTIFACT_STORE_WRITE`): upload new artifacts.
    [[nodiscard]] bool artifact_store_write() const;
    /// `build.artifact-keys`: keys that must have signed the store's entries.
    [[nodiscard]] std::vector<std::string> artifact_keys() const;
    /// `build.artifact-signing-key`: the secret key to sign uploads with.
    [[nodiscard]] std::optional<std::string> artifact_signing_key() const;
    /// `source.vendor` (or `$CX_VENDOR`): build from vendored sources only.
    [[nodiscard]] std::optional<std::filesystem::path> vendor_dir() const;
    /** `conan.profile`: the Conan profile cx starts from instead of a detected one. */
    [[nodiscard]] std::optional<std::string> conan_profile() const;
    /** `conan.remotes`: the only Conan remotes cx lets Conan use; empty: Conan's own list. */
    [[nodiscard]] std::vector<std::string> conan_remotes() const;
    /** `conan.home = "user"`: Conan's own home instead of `<cache>/conan`. */
    [[nodiscard]] bool conan_user_home() const;
    /// `audit.database` (or `$CX_AUDIT_DB`): the advisory database for `cx audit`.
    [[nodiscard]] std::optional<std::string> audit_database() const;
    /// The keys that must have signed a registry's index (empty: unsigned is fine).
    [[nodiscard]] std::vector<std::string> keys(const std::optional<std::string>& name) const;
    /**
     * @brief Whether a registry must have a signed list of its files (`files.toml`), even when cx sees it first.
     *
     * @param name The registry's name; none: the default one
     * @return `registries.<name>.signed-list`; without it, true for the public index only
     */
    [[nodiscard]] bool requires_signed_list(const std::optional<std::string>& name) const;
    /// `term.color` ("auto", "always" or "never"), if set.
    [[nodiscard]] std::optional<std::string> color() const;
    /// `tools.<name>` (or `$CX_<NAME>`, e.g. `CX_CLANG_FORMAT`) for an external tool:
    /// "auto", "system", "managed", or a program. nullopt when neither is set.
    [[nodiscard]] std::optional<Entry> tool(std::string_view name) const;
    /// `tools.mirror` (or `$CX_TOOLS_MIRROR`): where to download pinned tools from instead.
    [[nodiscard]] std::optional<std::string> tools_mirror() const;

    /**
     * @brief An alias from `[alias]`.
     *
     * @param name The alias, e.g. "br"
     * @return Its words (a string value split on whitespace, a list as it is) and the file
     *         it came from, or nullopt when there is no such alias
     */
    [[nodiscard]] std::optional<std::pair<std::vector<std::string>, std::string>> alias(std::string_view name) const;

    /**
     * @brief The names of every alias in `[alias]`.
     *
     * @return The names, sorted
     */
    [[nodiscard]] std::vector<std::string> alias_names() const;

    /**
     * @brief A named project template from `[templates]`.
     *
     * @param name The template's name, e.g. "acme-lib"
     * @return Its source (a directory, relative ones resolved against the file's project, or a
     *         git URL) and the file it came from, or nullopt when there is no such template
     */
    [[nodiscard]] std::optional<std::pair<std::string, std::string>> template_source(std::string_view name) const;
};

/**
 * @brief The environment variable with a registry's token.
 *
 * @param name The registry's name; nullopt is the default one
 * @return `CX_TOKEN`, or `CX_TOKEN_<NAME>`
 */
std::string token_variable(const std::optional<std::string>& name);

/// A function that returns the registry's token when a request first needs it, so a
/// build that makes no requests runs no credential provider.
std::function<Result<std::optional<std::string>>()> token_source(const std::optional<std::string>& name);

/**
 * @brief A function that returns the mirror's token when a request to the mirror first needs it.
 *
 * @param name The registry (nullopt: the default one)
 * @return The token source
 */
std::function<Result<std::optional<std::string>>()> mirror_token_source(const std::optional<std::string>& name);

/// The name of a registry as used in keys, environment variables and messages.
std::string registry_name(const std::optional<std::string>& name);

/// `$XDG_CONFIG_HOME/cx`, else `%APPDATA%\cx` on Windows, else `~/.config/cx`.
Result<std::filesystem::path> user_dir();

/// The nearest `.cx/config.toml` at or above `start`, if any.
std::optional<std::filesystem::path> find_project_file(const std::filesystem::path& start);

/// Merges parsed files (lowest precedence first) into a Config, validating every key.
Result<Config> merge(const std::vector<Layer>& layers, std::optional<Layer> credentials = std::nullopt);

/// Loads the user, project and credentials files that apply to `cwd`.
Result<Config> load(const std::filesystem::path& cwd);

/// The configuration of this run. cli::main loads it; until then (e.g. in unit
/// tests) it is empty, so only environment variables apply.
const Config& current();
void set_current(Config config);

/// Fails for keys cx does not know.
Result<void> check_key(std::string_view key);

/// Checks a key and turns a command-line value into the TOML value stored for it:
/// ("build.jobs", "8") -> 8. Fails for unknown keys and invalid values.
Result<toml::Value> parse_setting(std::string_view key, std::string_view text);

/// Renders a value the way `cx config get` prints it (strings unquoted).
std::string display(const toml::Value& value);

/// Renders a value as TOML for writing it to a file.
std::string to_toml(const toml::Value& value);

/// Every setting for `cx config list`, including those that come from environment
/// variables, as (key, value, origin), sorted by key.
struct Listed {
    std::string key;
    std::string value;
    std::string origin;
};
std::vector<Listed> list(const Config& config);

/// Writes `text` to a file only its owner can read (credentials.toml).
Result<void> write_private_file(const std::filesystem::path& file, std::string_view text);

} // namespace cx::config

/**
 * @file config.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Reading, merging and editing the configuration files and `credentials.toml`.
 */
#include "cx/config/config.hpp"

#include "cx/buildsys/cache.hpp"
#include "cx/config/credential.hpp"
#include "cx/config/default_registry.hpp"
#include "cx/formats/signing.hpp"
#include "cx/formats/toml_schema.hpp"
#include "cx/support/fs.hpp"
#include "cx/support/term.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cstdlib>
#include <format>
#include <fstream>
#include <ranges>
#include <string_view>
#include <utility>

#ifndef _WIN32
extern char** environ;
#endif

namespace cx::config {
namespace {

using std::filesystem::path;
using toml_schema::Kind;
using toml_schema::TableView;

constexpr unsigned kDefaultRetries = 2;

std::optional<std::string> env(const std::string& name) {
    const char* value = std::getenv(name.c_str());
    if (value == nullptr || *value == '\0') {
        return std::nullopt;
    }
    return std::string{value};
}

/// "my-reg" -> "MY_REG", for environment variable names.
std::string env_suffix(std::string_view name) {
    std::string out;
    for (char c : name) {
        out += c == '-' ? '_' : static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    }
    return out;
}

std::string registry_variable(const std::optional<std::string>& name) {
    return name ? "CX_REGISTRY_" + env_suffix(*name) : std::string{"CX_REGISTRY"};
}

std::string mirror_variable(const std::optional<std::string>& name) {
    return name ? "CX_REGISTRY_MIRROR_" + env_suffix(*name) : std::string{"CX_REGISTRY_MIRROR"};
}

/// A mirror must be a URL cx accepts for registries, or a directory.
Result<void> check_mirror(std::string_view url, std::string_view where) {
    const auto scheme = url.find("://");
    if (url.empty() || (scheme != std::string_view::npos && !url.starts_with("https://") &&
                        !url.starts_with("http://") && !url.starts_with("file://"))) {
        return fail("`{}` must be an https://, http:// or file:// URL, or a directory", where);
    }
    return {};
}

bool valid_registry_name(std::string_view name) {
    return !name.empty() && std::ranges::all_of(name, [](char c) {
        return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '-' || c == '_';
    });
}

/// A credential provider in a config file: "cx:keychain", "helper --flag" or a list of arguments.
Result<std::vector<std::string>> provider_value(const toml::Value& value, std::string_view where,
                                                std::string_view origin) {
    std::vector<std::string> provider;
    if (value.is_string()) {
        provider = credential::parse(value.as_string());
    } else if (value.is_array()) {
        for (const auto& item : value.as_array()) {
            if (!item.is_string()) {
                return fail("in {}: `{}` must be a string or a list of strings", origin, where);
            }
            provider.push_back(item.as_string());
        }
    } else {
        return fail("in {}: `{}` must be a string or a list of strings", origin, where);
    }
    return credential::check(provider, where)
        .transform_error(context(std::format("in {}", origin)))
        .transform([&] { return std::move(provider); });
}

constexpr std::string_view kKnownKeys =
    "`registries.<name>`, `alias.<name>`, `templates.<name>`, `net.offline`, `net.retries`, `build.jobs`, "
    "`build.compiler-cache`, "
    "`build.artifact-cache`, "
    "`term.color`, `source.vendor`, `audit.database`, `tools.cmake`, `tools.ninja`, `tools.clang-format`, "
    "`tools.clang-tidy`, `tools.doxygen`, `tools.python`, `tools.scons`, `tools.vcpkg`, `tools.make`, "
    "`tools.autoreconf`, `tools.llvm-profdata`, `tools.llvm-cov`, `tools.gcov`, `tools.pkg-config`, "
    "`tools.gdb`, `tools.lldb`, `tools.devenv`, `tools.conan`, `tools.xmake`, `conan.profile`, `conan.remotes`, "
    "`conan.home`, "
    "`tools.mirror`, `cache.auto-gc`, `archive.max-size`, "
    "`archive.max-entries`, `archive.max-ratio`, `archive.max-path`, `build.artifact-store`, "
    "`build.artifact-store-write`, "
    "`build.artifact-keys`, `build.artifact-signing-key`, `build.compile-commands`, `build.backend`";

/// The words of an alias: a string split on whitespace, or a list of strings as they are.
/// Empty when the value is neither (a list item that isn't a string becomes "").
std::vector<std::string> alias_words(const toml::Value& value) {
    std::vector<std::string> out;
    if (value.is_string()) {
        std::string word;
        for (char c : value.as_string() + " ") {
            if (std::isspace(static_cast<unsigned char>(c)) == 0) {
                word += c;
            } else if (!word.empty()) {
                out.push_back(std::exchange(word, {}));
            }
        }
    } else if (value.is_array()) {
        for (const auto& item : value.as_array()) {
            out.push_back(item.is_string() ? item.as_string() : std::string{});
        }
    }
    return out;
}

/// The external tools of provision.hpp, as `tools.<name>` keys.
constexpr std::array<std::string_view, 19> kToolNames{
    "cmake", "ninja",      "clang-format", "clang-tidy", "doxygen", "python", "scons",
    "vcpkg", "make",       "autoreconf",   "llvm-profdata", "llvm-cov", "gcov", "pkg-config",
    "gdb",   "lldb",       "devenv",       "conan",      "xmake"};

/// "clang-format" -> "CX_CLANG_FORMAT".
std::string tool_variable(std::string_view name) { return "CX_" + env_suffix(name); }

/// The limits of `archive.*` that are plain numbers (`archive.max-size` is a size).
bool is_archive_count(std::string_view key) {
    return key == "archive.max-entries" || key == "archive.max-ratio" || key == "archive.max-path";
}

bool is_tools_key(std::string_view key) {
    if (!key.starts_with("tools.")) {
        return false;
    }
    const auto name = key.substr(6);
    return name == "mirror" || std::ranges::contains(kToolNames, name);
}

/// Checks the value of a known key; `where` names it in errors.
Result<void> check_value(std::string_view key, const toml::Value& value) {
    if (key.starts_with("alias.")) {
        if (!valid_registry_name(key.substr(6))) {
            return fail("invalid alias name `{}`: use letters, digits, `-` and `_`", key.substr(6));
        }
        const auto words = alias_words(value);
        if (words.empty() || std::ranges::any_of(words, &std::string::empty)) {
            return fail("`{}` must be a command, e.g. \"build --release\" or [\"test\", \"--features\", \"full\"]",
                        key);
        }
        return {};
    }
    if (key.starts_with("templates.")) {
        if (!valid_registry_name(key.substr(10))) {
            return fail("invalid template name `{}`: use letters, digits, `-` and `_`", key.substr(10));
        }
        if (!value.is_string() || value.as_string().empty()) {
            return fail("`{}` must be a template's directory or git URL", key);
        }
        return {};
    }
    if (is_tools_key(key)) {
        if (!value.is_string() || value.as_string().empty()) {
            return fail("`{}` must be {}", key,
                        key == "tools.mirror" ? "a URL or directory"
                                              : "\"auto\", \"system\", \"managed\", or a program (a path or a name "
                                                "in PATH)");
        }
        return {};
    }
    if (key.starts_with("registries.") && key.substr(11).find('.') != std::string_view::npos) {
        const auto name = key.substr(11, key.find('.', 11) - 11);
        return fail("`{}` can't be set with `cx config set`; add `{} = ...` to the `[registries.{}]` table of the "
                    "config file instead",
                    key, key.substr(key.find('.', 11) + 1), name);
    }
    if (key.starts_with("registries.")) {
        if (!valid_registry_name(key.substr(11))) {
            return fail("invalid registry name `{}`: use letters, digits, `-` and `_`", key.substr(11));
        }
        if (!value.is_string() || value.as_string().empty()) {
            return fail("`{}` must be an index URL", key);
        }
        return {};
    }
    if (key == "net.offline") {
        return value.is_bool() ? Result<void>{} : fail("`net.offline` must be `true` or `false`");
    }
    if (key == "net.retries") {
        if (!value.is_integer() || value.as_integer() < 0 || value.as_integer() > 100) {
            return fail("`net.retries` must be a number from 0 to 100");
        }
        return {};
    }
    if (key == "archive.max-size") {
        const auto size = value.is_string() ? cache::parse_size(value.as_string()) : Result<std::uintmax_t>{0};
        if (!size || *size == 0) {
            return fail("`archive.max-size` must be a size like \"8GiB\"");
        }
        return {};
    }
    if (is_archive_count(key)) {
        if (!value.is_integer() || value.as_integer() < 1) {
            return fail("`{}` must be a positive number", key);
        }
        return {};
    }
    if (key == "build.jobs") {
        if (!value.is_integer() || value.as_integer() < 1 || value.as_integer() > 4096) {
            return fail("`build.jobs` must be a positive number");
        }
        return {};
    }
    if (key == "build.compiler-cache") {
        if (!value.is_string() || value.as_string().empty()) {
            return fail("`build.compiler-cache` must be \"auto\", \"ccache\", \"sccache\", \"none\" or a program");
        }
        return {};
    }
    if (key == "build.compile-commands") {
        if (!value.is_string() || value.as_string().empty()) {
            return fail("`build.compile-commands` must be \"root\", \"none\" or a directory relative to the project "
                        "root");
        }
        return {};
    }
    if (key == "build.backend") {
        if (!value.is_string() ||
            (value.as_string() != "cmake" && value.as_string() != "ninja" && value.as_string() != "auto")) {
            return fail("`build.backend` must be \"cmake\", \"ninja\" or \"auto\"");
        }
        return {};
    }
    if (key == "build.artifact-cache") {
        return value.is_bool() ? Result<void>{} : fail("`build.artifact-cache` must be `true` or `false`");
    }
    if (key == "build.artifact-store" || key == "build.artifact-signing-key") {
        if (!value.is_string() || value.as_string().empty()) {
            return fail("`{}` must be {}", key, key == "build.artifact-store" ? "a URL or directory" : "a file");
        }
        return {};
    }
    if (key == "build.artifact-store-write") {
        return value.is_bool() ? Result<void>{} : fail("`build.artifact-store-write` must be `true` or `false`");
    }
    if (key == "build.artifact-keys") {
        if (!value.is_array()) {
            return fail("`build.artifact-keys` must be a list of \"ed25519:<base64>\" keys");
        }
        for (const auto& item : value.as_array()) {
            if (!item.is_string() || !signing::parse_public_key(item.as_string())) {
                return fail("`build.artifact-keys` must be a list of \"ed25519:<base64>\" keys");
            }
        }
        return {};
    }
    if (key == "cache.auto-gc") {
        if (!value.is_string() || (value.as_string() != "off" && !cache::parse_age(value.as_string()))) {
            return fail("`cache.auto-gc` must be an age like \"90d\" (or \"off\")");
        }
        return {};
    }
    if (key == "conan.profile") {
        if (!value.is_string() || value.as_string().empty()) {
            return fail("`conan.profile` must be the name or path of a Conan profile");
        }
        return {};
    }
    if (key == "conan.home") {
        if (!value.is_string() || (value.as_string() != "isolated" && value.as_string() != "user")) {
            return fail("`conan.home` must be \"isolated\" (`<cache>/conan`, the default) or \"user\" (Conan's own "
                        "home, shared with your other projects)");
        }
        return {};
    }
    if (key == "conan.remotes") {
        const bool list = value.is_array() && std::ranges::all_of(value.as_array(), [](const toml::Value& v) {
            return v.is_string() && !v.as_string().empty();
        });
        if (!list) {
            return fail("`conan.remotes` must be a list of Conan remote names");
        }
        return {};
    }
    if (key == "source.vendor" || key == "audit.database") {
        if (!value.is_string() || value.as_string().empty()) {
            return fail("`{}` must be a {}", key, key == "source.vendor" ? "directory" : "git URL or directory");
        }
        return {};
    }
    if (key == "term.color") {
        if (!value.is_string() ||
            (value.as_string() != "auto" && value.as_string() != "always" && value.as_string() != "never")) {
            return fail("`term.color` must be \"auto\", \"always\" or \"never\"");
        }
        return {};
    }
    return fail("unknown configuration key `{}`; the known keys are {}", key, kKnownKeys);
}

/// Adds the settings of one parsed file to `out`, replacing those of earlier files.
Result<void> merge_layer(const Layer& layer, Config& out) {
    const auto add = [&](std::string key, toml::Value value) -> Result<void> {
        return check_value(key, value)
            .transform_error(toml::located(value, "not a valid value"))
            .transform([&] { out.entries.insert_or_assign(std::move(key), Entry{std::move(value), layer.origin}); })
            .transform_error(context(std::format("in {}", layer.origin)));
    };
    const auto section = [&](const TableView& top, std::string_view name,
                             std::initializer_list<toml_schema::Field> schema) -> Result<void> {
        const auto* table = top.table(name);
        if (table == nullptr) {
            return {};
        }
        return TableView::validate(*table, std::string{name}, schema, "config", layer.origin)
            .and_then([&](const TableView&) -> Result<void> {
                for (const auto& field : schema) {
                    if (const auto* v = toml::find(*table, field.key)) {
                        if (auto r = add(std::format("{}.{}", name, field.key), *v); !r) {
                            return r;
                        }
                    }
                }
                return {};
            });
    };
    return TableView::validate(layer.table, "",
                               {{"registries", Kind::Table},
                                {"alias", Kind::Table},
                                {"templates", Kind::Table},
                                {"net", Kind::Table},
                                {"build", Kind::Table},
                                {"term", Kind::Table},
                                {"source", Kind::Table},
                                {"audit", Kind::Table},
                                {"conan", Kind::Table},
                                {"toolchain", Kind::Table},
                                {"target", Kind::Table},
                                {"tools", Kind::Table},
                                {"registry", Kind::Table},
                                {"cache", Kind::Table},
                                {"archive", Kind::Table}},
                               "config", layer.origin)
        .and_then([&](const TableView& top) -> Result<void> {
            // A relative path is relative to the file's project, not the current directory.
            const auto resolve_path = [&](const toml::Value& value) -> toml::Value {
            if (value.is_string() && value.as_string().find("://") == std::string::npos &&
                !path{value.as_string()}.is_absolute() && !layer.base.empty()) {
                return (layer.base / value.as_string()).lexically_normal().string();
            }
            return value;
            };
            if (const auto* registries = top.table("registries")) {
                for (const auto& [name, value] : *registries) {
                    // `name = "<url>"`, or `[registries.name]` with `index` and trusted `keys`.
                    toml::Value url = value;
                    if (value.is_table()) {
                        auto view = TableView::validate(value.as_table(), "registries." + name,
                                                        {{"index", Kind::String},
                                                         {"keys", Kind::StringArray},
                                                         {"signed-list", Kind::Bool},
                                                         {"credential-provider", Kind::Any},
                                                         {"mirror", Kind::String},
                                                         {"mirror-archives", Kind::Bool},
                                                         {"mirror-credential-provider", Kind::Any}},
                                                        "config", layer.origin);
                        if (!view) {
                            return forward_error(view);
                        }
                        if (!valid_registry_name(name)) {
                            return fail("in {}: invalid registry name `{}`: use letters, digits, `-` and `_`",
                                        layer.origin, name);
                        }
                        // Where to download from instead; the identity stays `index`.
                        if (const auto* mirror = view->get("mirror")) {
                            const auto where = std::format("registries.{}.mirror", name);
                            if (auto ok = check_mirror(mirror->as_string(), where); !ok) {
                                return std::unexpected(
                                    std::move(ok).error().with_context(std::format("in {}", layer.origin)));
                            }
                            out.mirror_urls.insert_or_assign(name, Entry{resolve_path(*mirror), layer.origin});
                        }
                        if (const auto* archives = view->get("mirror-archives")) {
                            out.mirror_archives.insert_or_assign(name, archives->as_bool());
                        }
                        if (const auto* provider = view->get("mirror-credential-provider")) {
                            const auto where = std::format("registries.{}.mirror-credential-provider", name);
                            auto parsed = provider_value(*provider, where, layer.origin);
                            if (!parsed) {
                                return forward_error(parsed);
                            }
                            out.mirror_credential_providers.insert_or_assign(name, std::move(*parsed));
                        }
                        if (view->get("keys") != nullptr) {
                            out.registry_keys.insert_or_assign(name, view->strings("keys"));
                        }
                        if (const auto* required = view->get("signed-list")) {
                            out.signed_lists.insert_or_assign(name, required->as_bool());
                        }
                        if (const auto* provider = view->get("credential-provider")) {
                            const auto where = std::format("registries.{}.credential-provider", name);
                            auto parsed = provider_value(*provider, where, layer.origin);
                            if (!parsed) {
                                return forward_error(parsed);
                            }
                            out.credential_providers.insert_or_assign(name, std::move(*parsed));
                        }
                        const auto* index = view->get("index");
                        if (index == nullptr) {
                            continue; // only keys, for a registry whose URL comes from elsewhere
                        }
                        url = *index;
                    }
                    if (auto r = add("registries." + name, resolve_path(url)); !r) {
                        return r;
                    }
                }
            }
            if (const auto* aliases = top.table("alias")) {
                for (const auto& [name, value] : *aliases) {
                    if (auto r = add("alias." + name, value); !r) {
                        return r;
                    }
                }
            }
            // A relative template directory is relative to the file's project.
            if (const auto* templates = top.table("templates")) {
                for (const auto& [name, value] : *templates) {
                    if (auto r = add("templates." + name, resolve_path(value)); !r) {
                        return r;
                    }
                }
            }
            // Later files replace single fields, so a user file can set `cc` and a
            // project file `min-version`.
            const auto take = [](auto& into, const auto& from) {
            if (from) {
                into = from;
            }
            };
            if (const auto* tc = top.table("toolchain")) {
                auto parsed = parse_toolchain(*tc, layer.origin);
                if (!parsed) {
                    return forward_error(parsed);
                }
                take(out.toolchain.cc, parsed->cc);
                take(out.toolchain.cxx, parsed->cxx);
                take(out.toolchain.min_version, parsed->min_version);
                if (parsed->compiler) {
                    out.toolchain.compiler = parsed->compiler;
                    out.toolchain.compiler_origin = parsed->compiler_origin;
                }
            }
            if (const auto* targets = top.table("target")) {
                for (const auto& [triple, value] : *targets) {
                    if (!value.is_table()) {
                        return fail("in {}: `target.{}` must be a table", layer.origin, triple);
                    }
                    auto parsed = parse_platform(value.as_table(), triple, layer.base, layer.origin);
                    if (!parsed) {
                        return forward_error(parsed);
                    }
                    auto& merged = out.platforms[triple];
                    take(merged.toolchain_file, parsed->toolchain_file);
                    take(merged.sysroot, parsed->sysroot);
                    take(merged.runner, parsed->runner);
                    take(merged.cc, parsed->cc);
                    take(merged.cxx, parsed->cxx);
                    take(merged.cmake_defines, parsed->cmake_defines);
                    take(merged.static_link, parsed->static_link);
                }
            }
            if (const auto* registry = top.table("registry")) {
                auto view = TableView::validate(*registry, "registry", {{"global-credential-providers", Kind::Any}},
                                                "config", layer.origin);
                if (!view) {
                    return forward_error(view);
                }
                if (const auto* list = view->get("global-credential-providers")) {
                    constexpr std::string_view where = "registry.global-credential-providers";
                    if (!list->is_array()) {
                        return fail("in {}: `{}` must be a list, e.g. [\"cx:keychain\", \"cx:token\"]", layer.origin,
                                    where);
                    }
                    std::vector<std::vector<std::string>> providers;
                    for (const auto& item : list->as_array()) {
                        auto parsed = provider_value(item, where, layer.origin);
                        if (!parsed) {
                            return forward_error(parsed);
                        }
                        providers.push_back(std::move(*parsed));
                    }
                    out.global_credential_providers = std::move(providers);
                }
            }
            if (const auto* source = top.table("source")) {
                auto view = TableView::validate(*source, "source", {{"vendor", Kind::String}}, "config", layer.origin);
                if (!view) {
                    return forward_error(view);
                }
                if (const auto* vendor = view->get("vendor")) {
                    if (auto r = add("source.vendor", resolve_path(*vendor)); !r) {
                        return r;
                    }
                }
            }
            // Where Conan's settings start, and which remotes it may use.
            if (const auto* conan = top.table("conan")) {
                auto view = TableView::validate(
                    *conan, "conan",
                    {{"profile", Kind::String}, {"remotes", Kind::StringArray}, {"home", Kind::String}}, "config",
                    layer.origin);
                if (!view) {
                    return forward_error(view);
                }
                for (std::string_view key : {"profile", "remotes", "home"}) {
                    if (const auto* value = view->get(key)) {
                        if (auto r = add(std::format("conan.{}", key), *value); !r) {
                            return r;
                        }
                    }
                }
            }
            if (const auto* audit = top.table("audit")) {
                auto view = TableView::validate(*audit, "audit", {{"database", Kind::String}}, "config", layer.origin);
                if (!view) {
                    return forward_error(view);
                }
                if (const auto* db = view->get("database")) {
                    if (auto r = add("audit.database", resolve_path(*db)); !r) {
                        return r;
                    }
                }
            }
            if (const auto* tools = top.table("tools")) {
                // Keep in step with kToolNames.
                auto view = TableView::validate(*tools, "tools",
                                                {{"cmake", Kind::String},
                                                 {"ninja", Kind::String},
                                                 {"clang-format", Kind::String},
                                                 {"clang-tidy", Kind::String},
                                                 {"doxygen", Kind::String},
                                                 {"python", Kind::String},
                                                 {"scons", Kind::String},
                                                 {"vcpkg", Kind::String},
                                                 {"make", Kind::String},
                                                 {"autoreconf", Kind::String},
                                                 {"llvm-profdata", Kind::String},
                                                 {"llvm-cov", Kind::String},
                                                 {"gcov", Kind::String},
                                                 {"pkg-config", Kind::String},
                                                 {"gdb", Kind::String},
                                                 {"lldb", Kind::String},
                                                 {"devenv", Kind::String},
                                                 {"conan", Kind::String},
                                                 {"xmake", Kind::String},
                                                 {"mirror", Kind::String}},
                                                "config", layer.origin);
                if (!view) {
                    return forward_error(view);
                }
                std::vector<std::string> keys{"mirror"};
                keys.insert(keys.end(), kToolNames.begin(), kToolNames.end());
                for (const auto& key : keys) {
                    const auto* value = view->get(key);
                    if (value == nullptr) {
                        continue;
                    }
                    // A path to a program is relative to the project; a bare name is looked
                    // up in PATH, and "auto"/"system"/"managed" are kept as they are.
                    const bool is_path = key == "mirror" || value->as_string().find_first_of("/\\") != std::string::npos;
                    if (auto r = add("tools." + key, is_path ? resolve_path(*value) : *value); !r) {
                        return r;
                    }
                }
            }
            return section(top, "net", {{"offline", Kind::Bool}, {"retries", Kind::Integer}})
                .and_then([&] {
                    return section(top, "build",
                                   {{"jobs", Kind::Integer},
                                    {"compiler-cache", Kind::String},
                                    {"artifact-cache", Kind::Bool},
                                    {"artifact-store", Kind::String},
                                    {"artifact-store-write", Kind::Bool},
                                    {"artifact-keys", Kind::StringArray},
                                    {"artifact-signing-key", Kind::String},
                                    {"compile-commands", Kind::String},
                                    {"backend", Kind::String},
                                    {"module-scan", Kind::String}});
                })
                .and_then([&] { return section(top, "term", {{"color", Kind::String}}); })
                .and_then([&] { return section(top, "cache", {{"auto-gc", Kind::String}}); })
                .and_then([&] {
                    return section(top, "archive",
                                   {{"max-size", Kind::String},
                                    {"max-entries", Kind::Integer},
                                    {"max-ratio", Kind::Integer},
                                    {"max-path", Kind::Integer}});
                });
        });
}

Result<void> merge_credentials(const Layer& layer, Config& out) {
    return TableView::validate(layer.table, "", {{"registries", Kind::Table}}, "credentials", layer.origin)
        .and_then([&](const TableView& top) -> Result<void> {
            const auto* registries = top.table("registries");
            if (registries == nullptr) {
                return {};
            }
            for (const auto& [name, value] : *registries) {
                if (!value.is_table()) {
                    return fail("in {}: `registries.{}` must be a table with a `token`", layer.origin, name);
                }
                auto view = TableView::validate(value.as_table(), "registries." + name, {{"token", Kind::String}},
                                                "credentials", layer.origin);
                if (!view) {
                    return forward_error(view);
                }
                if (const auto token = view->string("token")) {
                    out.tokens.insert_or_assign(name, *token);
                }
            }
            out.credentials_origin = layer.origin;
            return {};
        });
}

/// A layer remembers its text so that errors can show the line. Credentials must not: the lines
/// around a mistake there contain tokens.
enum class ShowSource { Yes, No };

Result<std::optional<Layer>> read_layer(const path& file, std::string origin, path base, ShowSource show) {
    if (!fs::is_regular_file(file)) {
        return std::optional<Layer>{};
    }
    return fs::read_file(file).and_then([&](std::string text) {
        const auto name = file.string();
        auto table = toml::parse(text, name);
        if (show == ShowSource::Yes) {
            table = std::move(table).transform_error(in_source(name, text));
        } else {
            text.clear();
        }
        return std::move(table).transform([&](toml::Table parsed) {
            return std::optional{Layer{.origin = std::move(origin),
                                       .table = std::move(parsed),
                                       .base = std::move(base),
                                       .file = file,
                                       .text = std::move(text)}};
        });
    });
}

/// Like ssh: credentials other users can read are not used.
bool private_enough(const path& file) {
#ifdef _WIN32
    (void)file;
    return true;
#else
    std::error_code ec;
    const auto perms = std::filesystem::status(file, ec).permissions();
    if (ec) {
        return false;
    }
    using std::filesystem::perms;
    return (perms & (perms::group_all | perms::others_all)) == perms::none;
#endif
}

Config& global() {
    static Config config;
    return config;
}

} // namespace

std::string token_variable(const std::optional<std::string>& name) {
    return name ? "CX_TOKEN_" + env_suffix(*name) : std::string{"CX_TOKEN"};
}

const Entry* Config::find(std::string_view key) const {
    auto it = entries.find(key);
    return it == entries.end() ? nullptr : &it->second;
}

namespace {

/// The public index's URL and keys. Debug builds read them from `CX_TEST_DEFAULT_REGISTRY`
/// (`<URL> <KEYS>`, or `none`) when it is set, for the end-to-end test.
std::pair<std::string, std::string> default_registry() {
#ifndef NDEBUG
    if (const auto test = env("CX_TEST_DEFAULT_REGISTRY")) {
        if (*test == "none") {
            return {};
        }
        const auto space = test->find(' ');
        return {test->substr(0, space), space == std::string::npos ? std::string{} : test->substr(space + 1)};
    }
#endif
    return {std::string{kDefaultRegistryUrl}, std::string{kDefaultRegistryKeys}};
}

} // namespace

std::string registry_name(const std::optional<std::string>& name) { return name.value_or("default"); }

Result<std::string> Config::registry_url(const std::optional<std::string>& name) const {
    const auto variable = registry_variable(name);
    if (auto value = env(variable)) {
        return *value;
    }
    if (const auto* entry = find("registries." + registry_name(name))) {
        return entry->value.as_string();
    }
    if (const auto& [url, _] = default_registry(); !url.empty() && registry_name(name) == "default") {
        return url;
    }
    if (name) {
        return fail("registry `{0}` is not configured: run `cx config set registries.{0} <URL>`, or set {1} to its "
                    "index URL",
                    *name, variable);
    }
    return fail("no package registry is configured: run `cx config set registries.default <URL>` (or add "
                "`[registries] default = \"<URL>\"` to `.cx/config.toml`), or set CX_REGISTRY to an index URL "
                "(https://..., or file:///path/to/index)");
}

bool Config::uses_public_index() const {
    return !env(registry_variable(std::nullopt)) && find("registries.default") == nullptr &&
           !default_registry().first.empty();
}

std::optional<Mirror> Config::mirror(const std::optional<std::string>& name) const {
    const auto registry = registry_name(name);
    Mirror out;
    if (auto it = mirror_archives.find(registry); it != mirror_archives.end()) {
        out.archives = it->second;
    }
    const auto variable = mirror_variable(name);
    if (auto value = env(variable)) {
        out.url = *value;
        out.origin = std::format("environment variable `{}`", variable);
        return out;
    }
    if (auto it = mirror_urls.find(registry); it != mirror_urls.end()) {
        out.url = it->second.value.as_string();
        out.origin = it->second.origin;
        return out;
    }
    return std::nullopt;
}

Result<std::optional<std::string>> Config::mirror_token(const std::optional<std::string>& name) const {
    const auto registry = registry_name(name);
    auto it = mirror_credential_providers.find(registry);
    const auto found = mirror(name);
    if (it == mirror_credential_providers.end() || !found) {
        return std::optional<std::string>{};
    }
    // Its own name, so `cx:token` and `cx:keychain` keep the mirror's token apart from the registry's.
    const auto key = registry + "-mirror";
    if (auto cached = provider_tokens.find(key); cached != provider_tokens.end()) {
        return cached->second;
    }
    const credential::Request request{.registry = key, .index_url = found->url};
    return credential::get(it->second, request, tokens).transform([&](std::optional<std::string> token) {
        provider_tokens.insert_or_assign(key, token);
        return token;
    });
}

std::vector<std::vector<std::string>> Config::providers(const std::optional<std::string>& name) const {
    if (auto it = credential_providers.find(registry_name(name)); it != credential_providers.end()) {
        return {it->second};
    }
    if (!global_credential_providers.empty()) {
        return global_credential_providers;
    }
    return {{"cx:token"}};
}

Result<std::optional<std::string>> Config::token(const std::optional<std::string>& name) const {
    if (auto value = env(token_variable(name))) {
        return value;
    }
    const auto registry = registry_name(name);
    if (auto it = provider_tokens.find(registry); it != provider_tokens.end()) {
        return it->second;
    }
    auto url = registry_url(name);
    const credential::Request request{.registry = registry, .index_url = url ? *url : std::string{}};
    for (const auto& provider : providers(name)) {
        auto found = credential::get(provider, request, tokens);
        if (!found) {
            return forward_error(found);
        }
        if (*found) {
            provider_tokens.insert_or_assign(registry, *found);
            return found;
        }
    }
    provider_tokens.insert_or_assign(registry, std::nullopt);
    return std::optional<std::string>{};
}

std::function<Result<std::optional<std::string>>()> token_source(const std::optional<std::string>& name) {
    return [name] { return current().token(name); };
}

std::function<Result<std::optional<std::string>>()> mirror_token_source(const std::optional<std::string>& name) {
    return [name] { return current().mirror_token(name); };
}

std::optional<bool> Config::offline() const {
    if (auto value = env("CX_OFFLINE")) {
        return *value != "0";
    }
    if (const auto* entry = find("net.offline")) {
        return entry->value.as_bool();
    }
    return std::nullopt;
}

archive::Limits Config::archive_limits() const {
    archive::Limits limits;
    if (const auto* entry = find("archive.max-size")) {
        limits.max_size = cache::parse_size(entry->value.as_string()).value_or(limits.max_size);
    }
    for (const auto& [key, limit] : {std::pair{"archive.max-entries", std::ref(limits.max_entries)},
                                     std::pair{"archive.max-ratio", std::ref(limits.max_ratio)},
                                     std::pair{"archive.max-path", std::ref(limits.max_path)}}) {
        if (const auto* entry = find(key)) {
            limit.get() = static_cast<std::uint64_t>(entry->value.as_integer());
        }
    }
    return limits;
}

unsigned Config::retries() const {
    const auto* entry = find("net.retries");
    return entry != nullptr ? static_cast<unsigned>(entry->value.as_integer()) : kDefaultRetries;
}

std::optional<unsigned> Config::jobs() const {
    const auto* entry = find("build.jobs");
    return entry != nullptr ? std::optional{static_cast<unsigned>(entry->value.as_integer())} : std::nullopt;
}

std::string Config::compiler_cache() const {
    if (auto value = env("CX_COMPILER_CACHE")) {
        return *value;
    }
    const auto* entry = find("build.compiler-cache");
    return entry != nullptr ? entry->value.as_string() : std::string{"auto"};
}

std::optional<std::pair<std::string, std::string>> Config::build_backend() const {
    if (auto value = env("CX_BUILD_BACKEND")) {
        return std::pair{*value, std::string{"`CX_BUILD_BACKEND`"}};
    }
    const auto* entry = find("build.backend");
    if (entry == nullptr) {
        return std::nullopt;
    }
    return std::pair{entry->value.as_string(), std::format("`build.backend` in {}", entry->origin)};
}

std::optional<std::pair<std::string, std::string>> Config::module_scan() const {
    if (auto value = env("CX_MODULE_SCAN")) {
        return std::pair{*value, std::string{"`CX_MODULE_SCAN`"}};
    }
    const auto* entry = find("build.module-scan");
    if (entry == nullptr) {
        return std::nullopt;
    }
    return std::pair{entry->value.as_string(), std::format("`build.module-scan` in {}", entry->origin)};
}

std::string Config::compile_commands() const {
    if (auto value = env("CX_BUILD_COMPILE_COMMANDS")) {
        return *value;
    }
    const auto* entry = find("build.compile-commands");
    return entry != nullptr ? entry->value.as_string() : std::string{"root"};
}

bool Config::artifact_cache() const {
    if (auto value = env("CX_ARTIFACT_CACHE")) {
        return *value != "0" && *value != "false";
    }
    const auto* entry = find("build.artifact-cache");
    return entry != nullptr && entry->value.as_bool();
}

std::optional<std::string> Config::artifact_store() const {
    if (auto value = env("CX_ARTIFACT_STORE")) {
        return value;
    }
    const auto* entry = find("build.artifact-store");
    return entry != nullptr ? std::optional{entry->value.as_string()} : std::nullopt;
}

bool Config::artifact_store_write() const {
    if (auto value = env("CX_ARTIFACT_STORE_WRITE")) {
        return *value != "0" && *value != "false";
    }
    const auto* entry = find("build.artifact-store-write");
    return entry != nullptr && entry->value.as_bool();
}

std::vector<std::string> Config::artifact_keys() const {
    std::vector<std::string> out;
    if (const auto* entry = find("build.artifact-keys"); entry != nullptr && entry->value.is_array()) {
        for (const auto& item : entry->value.as_array()) {
            out.push_back(item.as_string());
        }
    }
    return out;
}

std::optional<std::string> Config::artifact_signing_key() const {
    const auto* entry = find("build.artifact-signing-key");
    return entry != nullptr ? std::optional{entry->value.as_string()} : std::nullopt;
}

std::optional<std::filesystem::path> Config::vendor_dir() const {
    if (auto value = env("CX_VENDOR")) {
        return path{*value};
    }
    const auto* entry = find("source.vendor");
    return entry != nullptr ? std::optional{path{entry->value.as_string()}} : std::nullopt;
}

std::optional<std::string> Config::conan_profile() const {
    const auto* entry = find("conan.profile");
    return entry != nullptr ? std::optional{entry->value.as_string()} : std::nullopt;
}

std::vector<std::string> Config::conan_remotes() const {
    std::vector<std::string> out;
    if (const auto* entry = find("conan.remotes"); entry != nullptr && entry->value.is_array()) {
        for (const auto& item : entry->value.as_array()) {
            out.push_back(item.as_string());
        }
    }
    return out;
}

bool Config::conan_user_home() const {
    const auto* entry = find("conan.home");
    return entry != nullptr && entry->value.as_string() == "user";
}

std::optional<std::string> Config::audit_database() const {
    if (auto value = env("CX_AUDIT_DB")) {
        return value;
    }
    const auto* entry = find("audit.database");
    return entry != nullptr ? std::optional{entry->value.as_string()} : std::nullopt;
}

std::vector<std::string> Config::keys(const std::optional<std::string>& name) const {
    if (auto it = registry_keys.find(registry_name(name)); it != registry_keys.end()) {
        return it->second;
    }
    // The public index is signed, and nobody has to configure that. Only for its own URL: another
    // registry named `default` has its own keys, or none.
    std::vector<std::string> out;
    const auto& [url, built_in] = default_registry();
    if (const auto used = registry_url(name); url.empty() || !used || *used != url) {
        return out;
    }
    for (const auto part : built_in | std::views::split(',')) {
        out.emplace_back(part.begin(), part.end());
    }
    return out;
}

bool Config::requires_signed_list(const std::optional<std::string>& name) const {
    if (const auto it = signed_lists.find(registry_name(name)); it != signed_lists.end()) {
        return it->second;
    }
    const auto url = default_registry().first;
    const auto used = registry_url(name);
    return !url.empty() && used && *used == url;
}

std::optional<std::string> Config::color() const {
    const auto* entry = find("term.color");
    return entry != nullptr ? std::optional{entry->value.as_string()} : std::nullopt;
}

std::optional<std::pair<std::vector<std::string>, std::string>> Config::alias(std::string_view name) const {
    const auto* entry = find("alias." + std::string{name});
    if (entry == nullptr) {
        return std::nullopt;
    }
    return std::pair{alias_words(entry->value), entry->origin};
}

std::optional<std::pair<std::string, std::string>> Config::template_source(std::string_view name) const {
    const auto* entry = find("templates." + std::string{name});
    if (entry == nullptr || !entry->value.is_string()) {
        return std::nullopt;
    }
    return std::pair{entry->value.as_string(), entry->origin};
}

std::vector<std::string> Config::alias_names() const {
    std::vector<std::string> out;
    for (const auto& [key, _] : entries) {
        if (key.starts_with("alias.")) {
            out.push_back(key.substr(6));
        }
    }
    return out;
}

std::optional<Entry> Config::tool(std::string_view name) const {
    const auto variable = tool_variable(name);
    if (auto value = env(variable)) {
        return Entry{.value = toml::Value{*value}, .origin = std::format("environment variable `{}`", variable)};
    }
    const auto* entry = find("tools." + std::string{name});
    return entry != nullptr ? std::optional{*entry} : std::nullopt;
}

std::optional<std::string> Config::tools_mirror() const {
    if (auto value = env("CX_TOOLS_MIRROR")) {
        return value;
    }
    const auto* entry = find("tools.mirror");
    return entry != nullptr ? std::optional{entry->value.as_string()} : std::nullopt;
}

Result<path> user_dir() {
    // An explicit XDG_CONFIG_HOME wins everywhere (the tests rely on it).
    if (auto xdg = env("XDG_CONFIG_HOME")) {
        return path{*xdg} / "cx";
    }
#ifdef _WIN32
    if (auto appdata = env("APPDATA")) {
        return path{*appdata} / "cx";
    }
#endif
    if (auto home = env("HOME")) {
        return path{*home} / ".config" / "cx";
    }
    return fail("cannot determine the configuration directory; set XDG_CONFIG_HOME");
}

std::optional<path> find_project_file(const path& start) {
    auto dir = fs::absolute(start);
    if (!dir) {
        return std::nullopt;
    }
    for (auto current = *dir;; current = current.parent_path()) {
        if (fs::is_regular_file(current / ".cx" / "config.toml")) {
            return current / ".cx" / "config.toml";
        }
        if (!current.has_parent_path() || current.parent_path() == current) {
            return std::nullopt;
        }
    }
}

Result<Config> merge(const std::vector<Layer>& layers, std::optional<Layer> credentials) {
    Config config;
    for (const auto& layer : layers) {
        auto r = merge_layer(layer, config);
        if (!r && !layer.text.empty()) {
            r = std::move(r).transform_error(in_source(layer.file.string(), layer.text));
        }
        if (!r) {
            return forward_error(r);
        }
        if (!layer.file.empty()) {
            config.files.push_back(layer.file);
        }
    }
    if (credentials) {
        if (auto r = merge_credentials(*credentials, config); !r) {
            return forward_error(r);
        }
    }
    return config;
}

Result<Config> load(const path& cwd) {
    return user_dir()
        .and_then([&](const path& dir) -> Result<Config> {
            std::vector<Layer> layers;
            const auto user_file = dir / "config.toml";
            auto user =
                read_layer(user_file, std::format("user config `{}`", user_file.string()), dir, ShowSource::Yes);
            if (!user) {
                return forward_error(user);
            }
            if (*user) {
                layers.push_back(std::move(**user));
            }
            if (const auto project_file = find_project_file(cwd); project_file && *project_file != user_file) {
                auto project = read_layer(*project_file, std::format("project config `{}`", project_file->string()),
                                          project_file->parent_path().parent_path(), ShowSource::Yes);
                if (!project) {
                    return forward_error(project);
                }
                if (*project) {
                    layers.push_back(std::move(**project));
                }
            }
            std::optional<Layer> credentials;
            const auto credentials_file = dir / "credentials.toml";
            if (fs::is_regular_file(credentials_file)) {
                if (!private_enough(credentials_file)) {
                    term::warn(
                        std::format("`{0}` can be read by other users, so cx does not use it; run `chmod 600 {0}`",
                                    credentials_file.string()));
                } else {
                    auto parsed =
                        read_layer(credentials_file, std::format("credentials `{}`", credentials_file.string()), dir,
                                   ShowSource::No);
                    if (!parsed) {
                        return forward_error(parsed);
                    }
                    credentials = std::move(*parsed);
                }
            }
            return merge(layers, std::move(credentials));
        })
        .transform_error(with_kind(ErrorKind::Manifest));
}

const Config& current() { return global(); }

void set_current(Config config) { global() = std::move(config); }

Result<void> check_key(std::string_view key) {
    if (key.starts_with("alias.")) {
        if (!valid_registry_name(key.substr(6))) {
            return fail("invalid alias name `{}`: use letters, digits, `-` and `_`", key.substr(6));
        }
        return {};
    }
    if (key.starts_with("templates.")) {
        if (!valid_registry_name(key.substr(10))) {
            return fail("invalid template name `{}`: use letters, digits, `-` and `_`", key.substr(10));
        }
        return {};
    }
    if (key.starts_with("registries.")) {
        auto name = key.substr(11);
        for (std::string_view suffix : {".mirror-archives", ".mirror", ".keys", ".signed-list", ".credential-provider",
                                        ".mirror-credential-provider"}) {
            if (name.ends_with(suffix)) {
                name.remove_suffix(suffix.size());
                break;
            }
        }
        if (!valid_registry_name(name)) {
            return fail("invalid registry name `{}`: use letters, digits, `-` and `_`", name);
        }
        return {};
    }
    if (key == "net.offline" || key == "net.retries" || key == "build.jobs" || key == "term.color" ||
        key == "source.vendor" || key == "audit.database" || key == "build.compiler-cache" ||
        key == "build.artifact-cache" || key == "cache.auto-gc" || key == "build.artifact-store" ||
        key == "build.artifact-store-write" || key == "build.artifact-keys" || key == "build.artifact-signing-key" ||
        key == "build.compile-commands" || is_tools_key(key) || key.starts_with("token.") || key == "conan.profile" ||
        key == "conan.remotes" || key == "conan.home" || key == "archive.max-size" || is_archive_count(key)) {
        return {};
    }
    return fail("unknown configuration key `{}`; the known keys are {}", key, kKnownKeys);
}

Result<toml::Value> parse_setting(std::string_view key, std::string_view text) {
    const auto integer = [&]() -> Result<toml::Value> {
        std::int64_t n = 0;
        auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), n);
        if (ec != std::errc{} || ptr != text.data() + text.size()) {
            return fail("`{}` must be a number, not `{}`", key, text);
        }
        return toml::Value{n};
    };
    Result<toml::Value> value = [&]() -> Result<toml::Value> {
        if (key == "net.offline") {
            if (text != "true" && text != "false") {
                return fail("`net.offline` must be `true` or `false`, not `{}`", text);
            }
            return toml::Value{text == "true"};
        }
        if (key == "net.retries" || key == "build.jobs" || is_archive_count(key)) {
            return integer();
        }
        if (key == "build.artifact-store-write") {
            if (text != "true" && text != "false") {
                return fail("`build.artifact-store-write` must be `true` or `false`, not `{}`", text);
            }
            return toml::Value{text == "true"};
        }
        if (key == "build.artifact-cache") {
            if (text != "true" && text != "false") {
                return fail("`build.artifact-cache` must be `true` or `false`, not `{}`", text);
            }
            return toml::Value{text == "true"};
        }
        if (key == "build.artifact-keys" || key == "conan.remotes") {
            // A TOML list as it would be written in the file, or comma-separated keys (base64
            // has no commas): `cx config set build.artifact-keys ed25519:a,ed25519:b`.
            const auto first = text.find_first_not_of(" \t");
            if (first != std::string_view::npos && text[first] == '[') {
                return toml::parse(std::format("v = {}", text), "the value")
                    .and_then([&](const toml::Table& doc) -> Result<toml::Value> {
                        const auto* v = toml::find(doc, "v");
                        if (v == nullptr) {
                            return fail("`build.artifact-keys` must be a list of \"ed25519:<base64>\" keys");
                        }
                        return *v;
                    });
            }
            toml::Array keys;
            for (auto part : text | std::views::split(',')) {
                std::string_view item{part.begin(), part.end()};
                const auto start = item.find_first_not_of(" \t");
                if (start == std::string_view::npos) {
                    continue;
                }
                item = item.substr(start, item.find_last_not_of(" \t") - start + 1);
                keys.emplace_back(std::string{item});
            }
            return toml::Value{std::move(keys)};
        }
        return toml::Value{std::string{text}};
    }();
    return std::move(value).and_then([&](toml::Value v) {
        return check_value(key, v).transform([&] { return std::move(v); });
    });
}

std::string display(const toml::Value& value) {
    if (value.is_string()) {
        return value.as_string();
    }
    if (value.is_bool()) {
        return value.as_bool() ? "true" : "false";
    }
    if (value.is_integer()) {
        return std::to_string(value.as_integer());
    }
    if (value.is_array()) {
        return to_toml(value);
    }
    return std::string{value.type_name()};
}

std::string to_toml(const toml::Value& value) {
    if (value.is_array()) {
        std::string out = "[";
        for (std::size_t i = 0; i < value.as_array().size(); ++i) {
            out += (i == 0 ? "" : ", ") + to_toml(value.as_array()[i]);
        }
        return out + "]";
    }
    return value.is_string() ? toml::quote(value.as_string()) : display(value);
}

std::vector<Listed> list(const Config& config) {
    std::map<std::string, Listed> out;
    for (const auto& [key, entry] : config.entries) {
        out.insert_or_assign(key, Listed{key, to_toml(entry.value), entry.origin});
    }
    for (const auto& [name, keys] : config.registry_keys) {
        const auto key = "registries." + name + ".keys";
        std::string shown = "[";
        for (std::size_t i = 0; i < keys.size(); ++i) {
            shown += (i == 0 ? "" : ", ") + toml::quote(keys[i]);
        }
        out.insert_or_assign(key, Listed{key, shown + "]", "config files"});
    }
    for (const auto& [name, _] : config.tokens) {
        const auto key = "token." + name;
        out.insert_or_assign(key, Listed{key, "<hidden>", config.credentials_origin});
    }
    const auto provider_list = [](const std::vector<std::string>& provider) {
        std::string shown = "[";
        for (std::size_t i = 0; i < provider.size(); ++i) {
            shown += (i == 0 ? "" : ", ") + toml::quote(provider[i]);
        }
        return shown + "]";
    };
    for (const auto& [name, entry] : config.mirror_urls) {
        const auto key = "registries." + name + ".mirror";
        out.insert_or_assign(key, Listed{key, to_toml(entry.value), entry.origin});
    }
    for (const auto& [name, archives] : config.mirror_archives) {
        const auto key = "registries." + name + ".mirror-archives";
        out.insert_or_assign(key, Listed{key, archives ? "true" : "false", "config files"});
    }
    for (const auto& [name, required] : config.signed_lists) {
        const auto key = "registries." + name + ".signed-list";
        out.insert_or_assign(key, Listed{key, required ? "true" : "false", "config files"});
    }
    for (const auto& [name, provider] : config.credential_providers) {
        const auto key = "registries." + name + ".credential-provider";
        out.insert_or_assign(key, Listed{key, provider_list(provider), "config files"});
    }
    for (const auto& [name, provider] : config.mirror_credential_providers) {
        const auto key = "registries." + name + ".mirror-credential-provider";
        out.insert_or_assign(key, Listed{key, provider_list(provider), "config files"});
    }
    if (!config.global_credential_providers.empty()) {
        std::string shown = "[";
        for (std::size_t i = 0; i < config.global_credential_providers.size(); ++i) {
            shown += (i == 0 ? "" : ", ") + provider_list(config.global_credential_providers[i]);
        }
        const std::string key = "registry.global-credential-providers";
        out.insert_or_assign(key, Listed{key, shown + "]", "config files"});
    }
    // Environment variables win over the files.
#ifdef _WIN32
    char** env_list = _environ;
#else
    char** env_list = environ;
#endif
    for (char** e = env_list; e != nullptr && *e != nullptr; ++e) {
        const std::string_view item{*e};
        const auto eq = item.find('=');
        if (eq == std::string_view::npos || eq + 1 == item.size()) {
            continue;
        }
        const auto name = item.substr(0, eq);
        const auto value = std::string{item.substr(eq + 1)};
        const auto origin = std::format("environment variable `{}`", name);
        const auto lower = [](std::string_view s) {
            std::string r{s};
            std::ranges::transform(r, r.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            return r;
        };
        std::string key;
        std::string shown = toml::quote(value);
        if (name == "CX_REGISTRY") {
            key = "registries.default";
        } else if (name == "CX_REGISTRY_MIRROR") {
            key = "registries.default.mirror";
        } else if (name.starts_with("CX_REGISTRY_MIRROR_")) {
            key = "registries." + lower(name.substr(19)) + ".mirror";
        } else if (name.starts_with("CX_REGISTRY_")) {
            key = "registries." + lower(name.substr(12));
        } else if (name == "CX_OFFLINE") {
            key = "net.offline";
            shown = value != "0" ? "true" : "false";
        } else if (name == "CX_TOKEN") {
            key = "token.default";
            shown = "<hidden>";
        } else if (name.starts_with("CX_TOKEN_")) {
            key = "token." + lower(name.substr(9));
            shown = "<hidden>";
        } else if (name == "CX_ARTIFACT_STORE") {
            key = "build.artifact-store";
        } else if (name == "CX_ARTIFACT_STORE_WRITE") {
            key = "build.artifact-store-write";
        } else if (name == "CX_BUILD_COMPILE_COMMANDS") {
            key = "build.compile-commands";
        } else if (name == "CX_CACHE_AUTO_GC") {
            key = "cache.auto-gc";
        } else if (name == "CX_TOOLS_MIRROR") {
            key = "tools.mirror";
        } else if (const auto tool =
                       std::ranges::find_if(kToolNames, [&](std::string_view t) { return name == tool_variable(t); });
                   tool != kToolNames.end()) {
            key = "tools." + std::string{*tool};
        } else {
            continue;
        }
        out.insert_or_assign(key, Listed{key, shown, origin});
    }
    std::vector<Listed> sorted;
    for (auto& [_, item] : out) {
        sorted.push_back(std::move(item));
    }
    return sorted;
}

Result<void> write_private_file(const path& file, std::string_view text) {
    return fs::create_directories(file.parent_path()).and_then([&]() -> Result<void> {
        auto tmp = file;
        tmp += ".cx-tmp";
        std::error_code ec;
        {
            // Create it empty and restrict it before the secret is written.
            std::ofstream create{tmp, std::ios::binary | std::ios::trunc};
            if (!create) {
                return fail("could not write `{}`", file.string());
            }
        }
        using std::filesystem::perms;
        std::filesystem::permissions(tmp, perms::owner_read | perms::owner_write,
                                     std::filesystem::perm_options::replace, ec);
        if (ec) {
            return fail("could not restrict the permissions of `{}`: {}", file.string(), ec.message());
        }
        {
            std::ofstream out{tmp, std::ios::binary | std::ios::trunc};
            out.write(text.data(), static_cast<std::streamsize>(text.size()));
            if (!out) {
                return fail("could not write `{}`", file.string());
            }
        }
        std::filesystem::rename(tmp, file, ec);
        if (ec) {
            return fail("could not write `{}`: {}", file.string(), ec.message());
        }
        return {};
    });
}

} // namespace cx::config

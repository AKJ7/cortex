/**
 * @file index_import.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief The readers of vcpkg ports (portfile.cmake, vcpkg.json) and Conan recipes.
 */
#include "cx/registry/index_import.hpp"

#include "cx/formats/json.hpp"
#include "cx/formats/spdx.hpp"
#include "cx/formats/yaml.hpp"
#include "cx/project/importer.hpp"
#include "cx/project/manifest.hpp"
#include "cx/resolve/version_set.hpp"
#include "cx/support/fs.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <format>
#include <map>
#include <ranges>
#include <set>
#include <string_view>

namespace cx::registry {
namespace {

using std::filesystem::path;

/// Stands for the unpacked sources in expanded CMake values.
constexpr std::string_view kSources = "<sources>";

std::string lower(std::string_view text) {
    std::string out;
    for (const char c : text) {
        out += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

std::string_view trim(std::string_view s) {
    const auto first = s.find_first_not_of(" \t\r\n");
    return first == std::string_view::npos ? std::string_view{}
                                           : s.substr(first, s.find_last_not_of(" \t\r\n") - first + 1);
}

std::string replace_all(std::string text, std::string_view from, std::string_view to) {
    for (std::size_t at = 0; !from.empty() && (at = text.find(from, at)) != std::string::npos; at += to.size()) {
        text.replace(at, from.size(), to);
    }
    return text;
}

std::vector<std::string> split(std::string_view text, char separator) {
    std::vector<std::string> out;
    for (const auto part : text | std::views::split(separator)) {
        if (const std::string_view item{part.begin(), part.end()}; !item.empty()) {
            out.emplace_back(item);
        }
    }
    return out;
}

/// Whether cx can unpack the archive, by its name: `.tar.xz` and the like are left out, and
/// a name that says nothing (`.../download`) is given the benefit of the doubt.
bool readable_archive(std::string_view url) {
    const auto name = lower(url.substr(0, url.find_first_of("?#")));
    return std::ranges::none_of(std::array{".tar.xz", ".txz", ".tar.bz2", ".tbz2", ".tar.lz", ".tar.zst", ".7z"},
                                [&](std::string_view ext) { return name.ends_with(ext); });
}

/// Keeps the archives cx can read; an error when none is left.
Result<void> keep_readable(Recipe& recipe) {
    if (recipe.urls.empty()) {
        return fail("it names no archive cx can read from its text");
    }
    const auto first = recipe.urls.front();
    std::erase_if(recipe.urls, [](const std::string& url) { return !readable_archive(url) || !url.contains("://"); });
    if (recipe.urls.empty()) {
        return fail("its archive is `{}`, and cx only unpacks `.tar.gz` and `.zip`", first);
    }
    recipe.entry.url = recipe.urls.front();
    return {};
}

/// Sets the version from upstream's text, keeping that text for display.
Result<void> set_version(Recipe& recipe, const std::string& upstream) {
    auto semver = importer::semver_of(upstream);
    if (!semver && upstream.size() == 10 && upstream[4] == '-' && upstream[7] == '-') {
        // A date, "2024-01-05": numbers of a semver version have no leading zeros.
        std::string dotted;
        for (const auto& part : split(upstream, '-')) {
            const auto digits = std::min(part.find_first_not_of('0'), part.size() - 1);
            dotted += (dotted.empty() ? "" : ".") + part.substr(digits);
        }
        semver = importer::semver_of(dotted);
    }
    if (!semver) {
        return fail("its version `{}` has no semver equivalent", upstream);
    }
    return Version::parse(*semver).transform([&](Version version) {
        recipe.entry.version = std::move(version);
        recipe.entry.upstream_version = upstream;
    });
}

void set_license(Recipe& recipe, const std::string& license) {
    if (spdx::parse(license)) {
        recipe.entry.license = license;
    } else {
        recipe.notes.push_back(std::format("the license `{}` is not an SPDX expression", license));
    }
}

// --- vcpkg --------------------------------------------------------------------------

/// Reads a portfile.cmake: follows simple variables, and only commands that always run.
class Portfile {
public:
    Portfile(Recipe& recipe, path dir) : recipe_{recipe}, dir_{std::move(dir)} {}

    Result<void> read(const std::string& port, const std::string& version, std::string_view text) {
        variables_ = {{"PORT", port},
                      {"VERSION", version},
                      {"CMAKE_CURRENT_LIST_DIR", dir_.generic_string()},
                      {"CURRENT_PORT_DIR", dir_.generic_string()}};
        return importer::tokenize_cmake(text).transform([&](const std::vector<importer::CMakeCommand>& commands) {
            for (const auto& command : commands) {
                run(command);
            }
        });
    }

    [[nodiscard]] bool empty_package() const { return empty_package_; }

private:
    using Command = importer::CMakeCommand;

    void note(const Command& command, std::string_view what) {
        recipe_.notes.push_back(std::format("portfile.cmake:{}: {}", command.line, what));
    }

    /// The text with its `${...}` replaced; nullopt when one isn't known.
    [[nodiscard]] std::optional<std::string> expand(std::string_view text) const {
        std::string out;
        while (!text.empty()) {
            const auto at = text.find('$');
            out += text.substr(0, at);
            if (at == std::string_view::npos) {
                break;
            }
            text.remove_prefix(at);
            const auto end = text.find('}');
            if (!text.starts_with("${") || end == std::string_view::npos) {
                return std::nullopt; // $ENV{...}, a generator expression
            }
            const auto found = variables_.find(text.substr(2, end - 2));
            if (found == variables_.end()) {
                return std::nullopt; // also for a nested ${${...}}
            }
            out += found->second;
            text.remove_prefix(end + 1);
        }
        return out;
    }

    /// A command's arguments after its keywords: {"" -> positionals, "REPO" -> [...]}. An argument
    /// with an unknown variable is left out and listed in `unknown`.
    struct Arguments {
        std::map<std::string, std::vector<std::string>, std::less<>> values;
        std::map<std::string, std::vector<std::string>, std::less<>> unknown;

        [[nodiscard]] std::optional<std::string> one(std::string_view key) const {
            const auto it = values.find(key);
            return it == values.end() || it->second.empty() ? std::nullopt : std::optional{it->second.front()};
        }
        [[nodiscard]] std::vector<std::string> all(std::string_view key) const {
            const auto it = values.find(key);
            return it == values.end() ? std::vector<std::string>{} : it->second;
        }
        [[nodiscard]] bool has(std::string_view key) const { return values.contains(key); }
    };

    [[nodiscard]] Arguments arguments(const Command& command, const std::set<std::string_view>& keywords) const {
        Arguments out;
        std::string key;
        out.values[key];
        for (const auto& argument : command.arguments) {
            if (!argument.quoted && keywords.contains(argument.text)) {
                key = argument.text;
                out.values[key];
                continue;
            }
            auto value = expand(argument.text);
            if (!value) {
                out.unknown[key].push_back(argument.text);
            } else if (argument.quoted) {
                out.values[key].push_back(std::move(*value));
            } else {
                std::ranges::move(split(*value, ';'), std::back_inserter(out.values[key]));
            }
        }
        return out;
    }

    void run(const Command& command) {
        const auto& name = command.name;
        static constexpr std::array kOpen{"if", "foreach", "while", "function", "macro"};
        static constexpr std::array kClose{"endif", "endforeach", "endwhile", "endfunction", "endmacro"};
        if (std::ranges::contains(kOpen, name)) {
            ++depth_;
            return;
        }
        if (std::ranges::contains(kClose, name)) {
            depth_ -= depth_ > 0 ? 1 : 0;
            return;
        }
        if (name == "set" || name == "string" || name == "list" || name == "vcpkg_check_features") {
            variable(command);
            return;
        }
        if (depth_ > 0) {
            conditional(command);
            return;
        }
        if (name.starts_with("vcpkg_from_") || name == "vcpkg_extract_source_archive" ||
            name == "vcpkg_extract_source_archive_ex") {
            source(command);
        } else if (name == "vcpkg_download_distfile") {
            distfile(command);
        } else if (name == "vcpkg_cmake_configure" || name == "vcpkg_configure_cmake") {
            configure(command);
        } else if (name == "file" || name == "configure_file") {
            file(command);
        } else {
            other(command);
        }
    }

    /// Commands that only matter to vcpkg's own install tree, wherever they are.
    [[nodiscard]] static bool only_packaging(const Command& command) {
        static constexpr std::array kPrefixes{"vcpkg_cmake_install",
                                              "vcpkg_install_cmake",
                                              "vcpkg_cmake_config_fixup",
                                              "vcpkg_fixup_",
                                              "vcpkg_copy_",
                                              "vcpkg_install_copyright",
                                              "vcpkg_check_linkage",
                                              "vcpkg_minimum_required",
                                              "vcpkg_find_acquire",
                                              "vcpkg_add_to_path",
                                              "vcpkg_list",
                                              "vcpkg_cmake_get_vars"};
        static constexpr std::array kNames{"message", "else", "elseif", "return", "include", "unset", "endblock"};
        return std::ranges::contains(kNames, command.name) ||
               std::ranges::any_of(kPrefixes, [&](std::string_view p) { return command.name.starts_with(p); });
    }

    [[nodiscard]] static bool mentions_sources(const Command& command) {
        return std::ranges::any_of(command.arguments, [](const auto& a) { return a.text.contains("SOURCE_PATH"); });
    }

    void conditional(const Command& command) {
        if (only_packaging(command)) {
            return;
        }
        if (command.name.starts_with("vcpkg_from_") || command.name.starts_with("vcpkg_extract_") ||
            command.name.ends_with("cmake_configure") || mentions_sources(command)) {
            note(command, std::format("`{}` only runs under a condition; it was left out", command.name));
        }
    }

    void other(const Command& command) {
        static constexpr std::array kBuilds{"vcpkg_configure_make",  "vcpkg_configure_meson", "vcpkg_build_nmake",
                                            "vcpkg_install_msbuild", "vcpkg_msbuild_install", "vcpkg_build_make",
                                            "vcpkg_make_configure"};
        if (std::ranges::contains(kBuilds, command.name)) {
            note(command, std::format("the port doesn't build with CMake (`{}`); the entry needs an overlay with a "
                                      "`cx.toml` or a `CMakeLists.txt`",
                                      command.name));
        } else if (!only_packaging(command) && mentions_sources(command)) {
            note(command, std::format("`{}` changes or runs something in the sources; it was left out", command.name));
        }
    }

    void variable(const Command& command) {
        const auto& args = command.arguments;
        const auto forget = [&](std::size_t index) {
            if (index < args.size()) {
                variables_.erase(args[index].text);
            }
        };
        if (command.name == "vcpkg_check_features") {
            for (std::size_t i = 0; i + 1 < args.size(); ++i) {
                if (args[i].text == "OUT_FEATURE_OPTIONS") {
                    feature_options_ = "${" + args[i + 1].text + "}";
                }
            }
            return;
        }
        if (command.name == "string") {
            // Only `string(REPLACE from to out input)`; other forms make their output unknown.
            if (args.size() == 5 && args[0].text == "REPLACE" && depth_ == 0) {
                const auto from = expand(args[1].text);
                const auto to = expand(args[2].text);
                const auto input = expand(args[4].text);
                if (from && to && input) {
                    variables_[args[3].text] = replace_all(*input, *from, *to);
                    return;
                }
                forget(3);
                return;
            }
            for (std::size_t i = 1; i < args.size(); ++i) {
                forget(i);
            }
            return;
        }
        const bool append = command.name == "list" && args.size() >= 2 && args[0].text == "APPEND";
        if (command.name == "list" && !append) {
            forget(1);
            return;
        }
        if (args.empty()) {
            return;
        }
        const auto& name = args[append ? 1 : 0].text;
        if (name == "VCPKG_POLICY_EMPTY_PACKAGE" && !append) {
            empty_package_ = empty_package_ || (depth_ == 0 && args.size() > 1 && args[1].text == "enabled");
            return;
        }
        std::string value;
        if (append) {
            const auto old = variables_.find(name);
            if (old == variables_.end()) {
                return;
            }
            value = old->second;
        }
        for (const auto& argument : args | std::views::drop(append ? 2 : 1)) {
            const auto part = expand(argument.text);
            if (!part || depth_ > 0) {
                variables_.erase(name); // its value depends on something cx doesn't know
                return;
            }
            value += (value.empty() ? "" : ";") + *part;
        }
        if (depth_ > 0) {
            variables_.erase(name);
            return;
        }
        variables_[name] = std::move(value);
    }

    void add_patches(const Command& command, const Arguments& args) {
        for (const auto& patch : args.all("PATCHES")) {
            const auto file = path{patch}.is_absolute() ? path{patch} : dir_ / patch;
            if (fs::is_regular_file(file)) {
                recipe_.patches.push_back(file);
            } else {
                note(command, std::format("the patch `{}` isn't a file of the port; it was left out", patch));
            }
        }
        if (const auto it = args.unknown.find("PATCHES"); it != args.unknown.end()) {
            for (const auto& patch : it->second) {
                note(command, std::format("the patches `{}` depend on a condition; they were left out", patch));
            }
        }
    }

    void source(const Command& command) {
        const auto args = arguments(command, {"OUT_SOURCE_PATH",
                                              "REPO",
                                              "REF",
                                              "SHA512",
                                              "HEAD_REF",
                                              "PATCHES",
                                              "GITHUB_HOST",
                                              "GITLAB_URL",
                                              "FILENAME",
                                              "ARCHIVE",
                                              "NO_REMOVE_ONE_LEVEL",
                                              "WORKING_DIRECTORY",
                                              "SOURCE_BASE",
                                              "BASE_DIRECTORY",
                                              "SKIP_PATCH_CHECK",
                                              "AUTHORIZATION_TOKEN",
                                              "FILE_DISAMBIGUATOR",
                                              "USE_TARBALL_API",
                                              "URL",
                                              "DISABLE_SSL",
                                              "TLS_VERIFY"});
        std::vector<std::string> urls;
        std::string hash = lower(args.one("SHA512").value_or(""));
        const auto repo = args.one("REPO");
        const auto ref = args.one("REF");
        if (command.name == "vcpkg_from_github" && repo && ref) {
            urls = {std::format("{}/{}/archive/{}.tar.gz", args.one("GITHUB_HOST").value_or("https://github.com"),
                                *repo, *ref)};
        } else if (command.name == "vcpkg_from_gitlab" && repo && ref) {
            urls = {std::format("{}/{}/-/archive/{}/{}-{}.tar.gz",
                                args.one("GITLAB_URL").value_or("https://gitlab.com"), *repo, *ref,
                                repo->substr(repo->rfind('/') + 1), replace_all(*ref, "/", "-"))};
        } else if (command.name == "vcpkg_from_bitbucket" && repo && ref) {
            urls = {std::format("https://bitbucket.org/{}/get/{}.tar.gz", *repo, *ref)};
        } else if (command.name == "vcpkg_from_sourceforge" && repo && args.one("FILENAME")) {
            urls = {std::format("https://downloads.sourceforge.net/project/{}/{}{}", *repo,
                                ref ? *ref + "/" : std::string{}, *args.one("FILENAME"))};
        } else if (command.name.starts_with("vcpkg_extract_source_archive")) {
            const auto positional = args.all("");
            const auto archive = args.one("ARCHIVE");
            const auto found = distfiles_.find(archive.value_or(""));
            if (found == distfiles_.end()) {
                note(command, "cx can't tell which archive this unpacks");
                return;
            }
            urls = found->second.first;
            hash = found->second.second;
        } else {
            note(command, std::format("cx can't tell the archive `{}` downloads", command.name));
            return;
        }
        // The variable the sources' directory goes into: OUT_SOURCE_PATH's, or the first argument.
        auto variable = args.one("OUT_SOURCE_PATH").value_or("");
        if (variable.empty() && !args.all("").empty()) {
            variable = args.all("").front();
        }
        if (!recipe_.urls.empty()) {
            note(command, std::format("a second archive, `{}`, isn't part of the entry", urls.front()));
            return;
        }
        variables_[variable] = std::string{kSources};
        recipe_.urls = std::move(urls);
        recipe_.sha512 = std::move(hash);
        if (args.has("NO_REMOVE_ONE_LEVEL")) {
            recipe_.entry.strip_prefix = "";
        }
        add_patches(command, args);
    }

    void distfile(const Command& command) {
        const auto args = arguments(command, {"URLS", "FILENAME", "SHA512", "HEADERS", "SKIP_SHA512", "SILENT_EXIT",
                                              "QUIET", "ALWAYS_REDOWNLOAD"});
        const auto name = args.one("");
        const auto urls = args.all("URLS");
        if (!name || urls.empty()) {
            note(command, "cx can't tell the file this downloads");
            return;
        }
        const auto id = std::format("<distfile {}>", *name);
        variables_[*name] = id;
        distfiles_[id] = {urls, lower(args.one("SHA512").value_or(""))};
    }

    void configure(const Command& command) {
        const auto args = arguments(command, {"SOURCE_PATH", "OPTIONS", "OPTIONS_DEBUG", "OPTIONS_RELEASE", "GENERATOR",
                                              "LOGFILE_BASE", "LOGNAME", "DISABLE_PARALLEL_CONFIGURE", "PREFER_NINJA",
                                              "NO_CHARSET_FLAG", "WINDOWS_USE_MSBUILD", "Z_GET_CMAKE_VARS_USAGE",
                                              "ADDITIONAL_BINARY_DIRS", "MAYBE_UNUSED_VARIABLES"});
        if (const auto source = args.one("SOURCE_PATH"); source && source->starts_with(kSources) &&
                                                         trim(source->substr(kSources.size())) != "" &&
                                                         *source != std::string{kSources} + "/") {
            note(command, std::format("the CMake project is in the archive's `{}`; add it to `strip-prefix`",
                                      source->substr(kSources.size() + 1)));
        }
        for (const auto& option : args.all("OPTIONS")) {
            const auto equals = option.find('=');
            if (!option.starts_with("-D") || equals == std::string::npos || option.contains(kSources) ||
                option.contains(dir_.generic_string())) {
                note(command, std::format("the option `{}` was left out", option));
                continue;
            }
            const auto key = option.substr(2, equals - 2);
            recipe_.entry.options[key.substr(0, key.find(':'))] = option.substr(equals + 1);
        }
        if (const auto it = args.unknown.find("OPTIONS"); it != args.unknown.end()) {
            for (const auto& option : it->second) {
                if (option != feature_options_) { // the features' own note covers those
                    note(command,
                         std::format("the option `{}` depends on a value cx doesn't know; it was left out", option));
                }
            }
        }
        for (std::string_view key : {"OPTIONS_DEBUG", "OPTIONS_RELEASE"}) {
            if (const auto options = args.all(key); !options.empty()) {
                note(command, std::format("{} `{}` was left out: an entry's options are the same for every profile",
                                          key, options.front()));
            }
        }
    }

    /// `file(COPY ... DESTINATION <sources>)` and `configure_file(... <sources>/...)` of the port's files.
    void file(const Command& command) {
        const bool configured = command.name == "configure_file";
        const auto args = arguments(command, {"COPY", "INSTALL", "DESTINATION", "RENAME", "COPYONLY", "@ONLY", "REMOVE",
                                              "REMOVE_RECURSE", "WRITE", "APPEND", "FILES_MATCHING"});
        std::vector<std::string> from;
        std::string to;
        if (configured) {
            const auto positional = args.all("");
            if (positional.size() == 2) {
                from = {positional[0]};
                to = positional[1];
            }
        } else {
            from = args.has("COPY") ? args.all("COPY") : args.all("INSTALL");
            to = args.one("DESTINATION").value_or("");
        }
        if (from.empty() || !to.starts_with(kSources)) {
            const bool changes = args.has("REMOVE") || args.has("REMOVE_RECURSE") || args.has("WRITE") ||
                                 args.has("APPEND") || to.starts_with(kSources);
            if (changes && mentions_sources(command)) {
                note(command, std::format("`{}` changes the sources; it was left out", command.name));
            }
            return;
        }
        auto directory = trim(std::string_view{to}.substr(kSources.size()));
        while (directory.starts_with('/')) {
            directory.remove_prefix(1);
        }
        while (directory.ends_with('/')) {
            directory.remove_suffix(1);
        }
        for (const auto& item : from) {
            const auto file = path{item}.is_absolute() ? path{item} : dir_ / item;
            const auto text = fs::is_regular_file(file) ? fs::read_file(file) : Result<std::string>{fail("no file")};
            if (!text) {
                note(command, std::format("`{}`, which goes into the sources, isn't a file of the port", item));
                continue;
            }
            if (configured && !args.has("COPYONLY") && (text->contains('@') || text->contains("${"))) {
                note(command, std::format("`{}` is filled in by `configure_file`; it was left out", item));
                continue;
            }
            const auto name =
                configured ? std::string{} : args.one("RENAME").value_or(file.filename().generic_string());
            recipe_.files.emplace_back(
                file, std::format("{}{}{}", directory, directory.empty() || name.empty() ? "" : "/", name));
        }
    }

    Recipe& recipe_;
    path dir_;
    std::map<std::string, std::string, std::less<>> variables_;
    std::map<std::string, std::pair<std::vector<std::string>, std::string>, std::less<>> distfiles_;
    std::string feature_options_;
    int depth_ = 0;
    bool empty_package_ = false;
};

std::optional<std::string> member(const json::Value& object, std::string_view key) {
    const auto* value = object.find(key);
    const auto* text = value == nullptr ? nullptr : value->as_string();
    return text == nullptr ? std::nullopt : std::optional{*text};
}

/// The version text of a vcpkg.json, whichever scheme it uses.
std::optional<std::string> port_version(const json::Value& manifest) {
    for (std::string_view key : {"version", "version-semver", "version-string", "version-date"}) {
        if (auto version = member(manifest, key)) {
            return version;
        }
    }
    return std::nullopt;
}

/// The first line of a vcpkg.json's description.
std::optional<std::string> port_description(const json::Value& manifest) {
    const auto* description = manifest.find("description");
    const auto* list = description == nullptr ? nullptr : description->as_array();
    if (list == nullptr || list->empty()) {
        return member(manifest, "description");
    }
    return list->front().as_string() == nullptr ? std::string{} : *list->front().as_string();
}

/// A port that installs nothing: it stands for a library of the system.
bool is_system_port(const path& dir) {
    Recipe ignored;
    Portfile portfile{ignored, dir};
    return fs::read_file(dir / "portfile.cmake")
               .and_then([&](const std::string& text) { return portfile.read("", "", text); })
               .has_value() &&
           portfile.empty_package() && ignored.urls.empty();
}

void vcpkg_dependencies(Recipe& recipe, const json::Value& manifest, const path& ports) {
    const auto* list = manifest.find("dependencies");
    if (list == nullptr || list->as_array() == nullptr) {
        return;
    }
    const auto note = [&](std::string what) { recipe.notes.push_back("vcpkg.json: " + std::move(what)); };
    for (const auto& item : *list->as_array()) {
        const auto* text = item.as_string();
        const auto port = text != nullptr ? std::optional{*text} : member(item, "name");
        const auto* host = item.find("host");
        if (!port || (host != nullptr && host->as_bool().value_or(false))) {
            continue; // tools of vcpkg's own build
        }
        const auto name = importer::package_name(*port);
        if (!name) {
            note(std::format("the dependency `{}` has no name cx accepts", *port));
            continue;
        }
        if (*port == recipe.name) {
            continue; // a feature of the port itself
        }
        if (is_system_port(ports / *port)) {
            note(std::format("`{}` is a library of the system, which an index can't list; the package needs it "
                             "installed",
                             *port));
            continue;
        }
        IndexDependency dep{.name = *name, .requirement = "*"};
        if (const auto minimum =
                member(item, "version>=").and_then([](const std::string& v) { return importer::semver_of(v); })) {
            dep.requirement = ">=" + *minimum;
        } else if (const auto sibling = fs::read_file(ports / *port / "vcpkg.json").and_then([](const std::string& t) {
                       return json::parse(t);
                   })) {
            // Ports of one checkout are built together, so its version is known to work.
            if (const auto version =
                    port_version(*sibling).and_then([](const std::string& v) { return importer::semver_of(v); })) {
                dep.requirement = "^" + *version;
            }
        }
        if (dep.requirement == "*") {
            note(std::format("no version of `{}` is known to work; its requirement is `*`", *port));
        }
        if (const auto* features = item.find("features");
            features != nullptr && features->as_array() != nullptr && !features->as_array()->empty()) {
            note(std::format("the features it asks `{}` for were left out", *port));
        }
        if (const auto platform = member(item, "platform")) {
            dep.platform = importer::vcpkg_platform(*platform);
            if (!dep.platform) {
                note(std::format("`{}` is only for `{}`, which has no cx `cfg(...)`; it was left out", *port,
                                 *platform));
                continue;
            }
        }
        if (std::ranges::contains(recipe.entry.dependencies, dep.name, &IndexDependency::name)) {
            note(std::format("`{}` is listed twice; only the first is in the entry", *port));
            continue;
        }
        recipe.origins[dep.name] = *port;
        recipe.entry.dependencies.push_back(std::move(dep));
    }
}

/// The targets of the first `target_link_libraries` in a port's `usage` file.
std::vector<std::string> usage_targets(const path& file) {
    const auto text = fs::read_file(file);
    if (!text) {
        return {};
    }
    constexpr std::string_view kCall = "target_link_libraries(";
    const auto at = text->find(kCall);
    const auto end = at == std::string::npos ? at : text->find(')', at);
    if (end == std::string::npos) {
        return {};
    }
    auto words = split(replace_all(text->substr(at + kCall.size(), end - at - kCall.size()), "\n", " "), ' ');
    std::vector<std::string> out;
    for (const auto& word : words | std::views::drop(1)) {
        if (word.contains("$")) {
            return {}; // a generator expression or a variable: not one plain target
        }
        if (word != "PRIVATE" && word != "PUBLIC" && word != "INTERFACE") {
            out.push_back(word);
        }
    }
    return out;
}

// --- Conan --------------------------------------------------------------------------

/// The string literals of a line of Python, or nullopt when one is an f-string.
std::optional<std::vector<std::string>> python_strings(std::string_view text) {
    std::vector<std::string> out;
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '#') {
            break;
        }
        if (text[i] != '"' && text[i] != '\'') {
            continue;
        }
        if (i > 0 && (text[i - 1] == 'f' || text[i - 1] == 'F') &&
            (i == 1 || std::isalnum(static_cast<unsigned char>(text[i - 2])) == 0)) {
            return std::nullopt;
        }
        const auto end = text.find(text[i], i + 1);
        if (end == std::string_view::npos) {
            return std::nullopt;
        }
        out.emplace_back(text.substr(i + 1, end - i - 1));
        i = end;
    }
    return out;
}

/// Reads what a conanfile.py states literally.
class Conanfile {
public:
    explicit Conanfile(Recipe& recipe) : recipe_{recipe} {}

    void read(std::string_view text) {
        std::vector<std::string_view> lines;
        for (const auto part : text | std::views::split('\n')) {
            lines.emplace_back(part.begin(), part.end());
        }
        for (std::size_t i = 0; i < lines.size(); ++i) {
            const auto indent = lines[i].find_first_not_of(' ');
            const auto content = trim(lines[i]);
            if (content.empty() || content.starts_with('#') || indent == std::string_view::npos) {
                continue;
            }
            number_ = i + 1;
            if (indent <= 4 && content.starts_with("def ")) {
                method_ = content.substr(4, content.find('(') == std::string_view::npos ? 0 : content.find('(') - 4);
                continue;
            }
            if (indent == 4) {
                method_ = {};
                std::string value{content};
                // description = ("..."
                //                "...")
                while (std::ranges::count(value, '(') > std::ranges::count(value, ')') && i + 1 < lines.size()) {
                    value += '\n';
                    value += trim(lines[++i]);
                }
                attribute(value);
            } else {
                statement(content, indent > 8);
            }
        }
        if (recipe_.entry.targets.empty() && !components_.empty()) {
            recipe_.entry.targets = std::move(components_);
        }
        if (!cmake_) {
            recipe_.notes.emplace_back("conanfile.py: the recipe doesn't build with CMake; the entry needs an overlay "
                                       "with a `cx.toml` or a `CMakeLists.txt`");
        }
    }

private:
    void note(std::string_view what) { recipe_.notes.push_back(std::format("conanfile.py:{}: {}", number_, what)); }

    static constexpr std::array<std::string_view, 4> kAttributes{"description", "homepage", "license", "package_type"};

    void attribute(std::string_view text) {
        const auto equals = text.find('=');
        const auto key = trim(text.substr(0, equals));
        if (equals == std::string_view::npos || !std::ranges::contains(kAttributes, key)) {
            return;
        }
        const auto strings = python_strings(text.substr(equals + 1));
        if (!strings || strings->empty()) {
            return;
        }
        if (key == "description") {
            std::string joined;
            for (const auto& part : *strings) {
                joined += part;
            }
            recipe_.entry.description = joined;
        } else if (key == "homepage") {
            recipe_.entry.homepage = strings->front();
        } else if (key == "license") {
            if (strings->size() == 1) {
                set_license(recipe_, strings->front());
            } else {
                note("the recipe lists several licenses without saying how they combine; set `license`");
            }
        } else if (strings->front() == "header-library") {
            cmake_ = true; // nothing to build
        }
    }

    void statement(std::string_view text, bool conditional) {
        if (text.contains("CMake(self)") || text.contains("CMakeToolchain(self)")) {
            cmake_ = true;
        }
        if (text.contains("self.requires(") && method_ == "requirements") {
            requirement(text, conditional);
        } else if (method_ == "generate" && (text.contains(".variables[") || text.contains(".cache_variables["))) {
            option(text, conditional);
        } else if (method_ == "package_info" && text.contains("set_property(") &&
                   text.contains("\"cmake_target_name\"")) {
            const auto strings = python_strings(text.substr(text.find("set_property(")));
            if (!strings || strings->size() < 2 || conditional) {
                note("a CMake target's name depends on a condition; check `targets`");
            } else if (text.contains("self.cpp_info.set_property(")) {
                recipe_.entry.targets = {(*strings)[1]};
            } else {
                components_.push_back((*strings)[1]);
            }
        } else if (method_ == "source" && (text.contains("replace_in_file(") || text.contains("rename("))) {
            note("the recipe edits the sources in Python; that was left out");
        }
    }

    void requirement(std::string_view text, bool conditional) {
        const auto strings = python_strings(text);
        const auto slash = strings && !strings->empty() ? strings->front().find('/') : std::string::npos;
        if (slash == std::string::npos) {
            note(std::format("`{}` was left out: cx can't tell its version", text));
            return;
        }
        const auto& reference = strings->front();
        if (conditional) {
            note(std::format("`{}` is only required under a condition; it was left out", reference));
            return;
        }
        const auto name = importer::package_name(reference.substr(0, slash));
        const auto requirement = conan_requirement(std::string_view{reference}.substr(slash + 1));
        if (!name || !requirement) {
            note(std::format("`{}` has no cx equivalent; it was left out", reference));
            return;
        }
        recipe_.origins[*name] = reference.substr(0, slash);
        recipe_.entry.dependencies.push_back({.name = *name, .requirement = *requirement});
    }

    void option(std::string_view text, bool conditional) {
        const auto open = text.find("ariables[");
        const auto close = text.find(']', open);
        const auto key = python_strings(text.substr(open, close - open));
        const auto equals = text.find('=', close);
        if (!key || key->size() != 1 || equals == std::string_view::npos) {
            note(std::format("`{}` was left out", text));
            return;
        }
        auto value = trim(text.substr(equals + 1));
        std::optional<std::string> literal;
        if (value == "True" || value == "False") {
            literal = value == "True" ? "ON" : "OFF";
        } else if (!value.empty() && std::ranges::all_of(value, [](char c) { return c >= '0' && c <= '9'; })) {
            literal = std::string{value};
        } else if (value.starts_with('"') && value.find('"', 1) == value.size() - 1) {
            literal = std::string{value.substr(1, value.size() - 2)};
        }
        if (!literal || conditional) {
            note(std::format("the option `{}` depends on the recipe's settings; it was left out", key->front()));
            return;
        }
        recipe_.entry.options[key->front()] = *literal;
    }

    Recipe& recipe_;
    std::string_view method_;
    std::vector<std::string> components_;
    std::size_t number_ = 0;
    bool cmake_ = false;
};

/// `<dir>/<sub>` when it is there (a whole checkout was given), else `dir`.
path inside_checkout(const path& dir, std::string_view sub) { return fs::is_directory(dir / sub) ? dir / sub : dir; }

Result<json::Value> read_yaml(const path& file) {
    return fs::read_file(file)
        .and_then([](const std::string& text) { return yaml::parse(text); })
        .transform_error(context(std::format("could not read `{}`", file.string())));
}

/// The versions of a recipe's config.yml and the folder of each.
Result<std::map<std::string, std::string>> conan_versions(const path& file) {
    return read_yaml(file).and_then([&](const json::Value& config) -> Result<std::map<std::string, std::string>> {
        const auto* versions = config.find("versions");
        if (versions == nullptr || versions->as_object() == nullptr) {
            return fail("`{}` has no `versions`", file.string());
        }
        std::map<std::string, std::string> out;
        for (const auto& [version, value] : *versions->as_object()) {
            if (const auto folder = member(value, "folder")) {
                out[version] = *folder;
            }
        }
        return out;
    });
}

Result<void> conan_sources(Recipe& recipe, const json::Value& data, const std::string& version, const path& dir) {
    const auto* sources = data.find("sources");
    const auto* source = sources == nullptr ? nullptr : sources->find(version);
    if (source == nullptr) {
        return fail("`conandata.yml` has no source for {}", version);
    }
    if (const auto* list = source->as_array(); list != nullptr && list->size() == 1) {
        source = &list->front();
    }
    const auto hash = member(*source, "sha256");
    const auto* url = source->find("url");
    if (!hash || url == nullptr) {
        return fail("version {} is made from several archives, which an index entry can't describe", version);
    }
    recipe.sha256 = lower(*hash);
    if (const auto* one = url->as_string()) {
        recipe.urls = {*one};
    } else if (const auto* list = url->as_array()) {
        for (const auto& item : *list) {
            if (const auto* text = item.as_string()) {
                recipe.urls.push_back(*text);
            }
        }
    }
    const auto* patches = data.find("patches");
    const auto* own = patches == nullptr ? nullptr : patches->find(version);
    if (own != nullptr && own->as_array() != nullptr) {
        for (const auto& patch : *own->as_array()) {
            const auto file = member(patch, "patch_file");
            if (!file || !fs::is_regular_file(dir / *file)) {
                recipe.notes.push_back(
                    std::format("conandata.yml: a patch of {} has no file; it was left out", version));
            } else if (const auto base = member(patch, "base_path"); base && *base != "." && *base != "src") {
                recipe.notes.push_back(
                    std::format("conandata.yml: `{}` applies below `{}`; it was left out", *file, *base));
            } else {
                recipe.patches.push_back(dir / *file);
            }
        }
    }
    return {};
}

} // namespace

Result<Recipe> from_vcpkg_port(const path& ports_dir, const std::string& port) {
    const auto ports = inside_checkout(ports_dir, "ports");
    const auto dir = ports / port;
    if (!fs::is_regular_file(dir / "portfile.cmake") || !fs::is_regular_file(dir / "vcpkg.json")) {
        return fail("`{}` has no port `{}` (a directory with `portfile.cmake` and `vcpkg.json`)", ports.string(), port);
    }
    Recipe recipe;
    const auto name = importer::package_name(port);
    if (!name) {
        return fail("the port `{}` has no name cx accepts", port);
    }
    recipe.name = *name;
    const auto text = fs::read_file(dir / "vcpkg.json");
    if (!text) {
        return std::unexpected(text.error());
    }
    const auto manifest =
        json::parse(*text).transform_error(context(std::format("could not read `{}`", (dir / "vcpkg.json").string())));
    if (!manifest) {
        return std::unexpected(manifest.error());
    }
    const auto version = port_version(*manifest);
    if (!version) {
        return fail("`{}` has no version", (dir / "vcpkg.json").string());
    }
    const auto canonical = fs::absolute(dir);
    if (!canonical) {
        return std::unexpected(canonical.error());
    }
    Portfile portfile{recipe, *canonical};
    const auto read = fs::read_file(dir / "portfile.cmake").and_then([&](const std::string& code) {
        return portfile.read(port, *version, code);
    });
    if (!read) {
        return std::unexpected(Error{read.error()}.with_context(std::format("port `{}`", port)));
    }
    if (portfile.empty_package() && recipe.urls.empty()) {
        recipe.system = true;
        return recipe;
    }
    if (auto ready = set_version(recipe, *version).and_then([&] { return keep_readable(recipe); }); !ready) {
        return std::unexpected(std::move(ready).error().with_context(std::format("port `{}`", port)));
    }
    recipe.entry.description = port_description(*manifest);
    recipe.entry.homepage = member(*manifest, "homepage");
    if (const auto license = member(*manifest, "license")) {
        set_license(recipe, *license);
    } else {
        recipe.notes.emplace_back(kNoLicenseNote);
    }
    if (const auto supports = member(*manifest, "supports")) {
        if (const auto platform = importer::vcpkg_platform(*supports)) {
            recipe.entry.platforms = {*platform};
        } else {
            recipe.notes.push_back(std::format(
                "vcpkg.json: it only supports `{}`, which has no cx `cfg(...)`; set `platforms`", *supports));
        }
    }
    vcpkg_dependencies(recipe, *manifest, ports);
    if (const auto* features = manifest->find("features"); features != nullptr && features->as_object() != nullptr) {
        std::string names;
        for (const auto& [feature, _] : *features->as_object()) {
            names += (names.empty() ? "`" : ", `") + feature + "`";
        }
        if (!names.empty()) {
            recipe.notes.push_back(std::format("vcpkg.json: the port's features ({}) have no direct equivalent; add "
                                               "them by hand with an overlay `cx.toml`",
                                               names));
        }
    }
    recipe.entry.targets = usage_targets(dir / "usage");
    if (recipe.entry.targets.empty()) {
        recipe.entry.targets = importer::known_targets(port);
    }
    return recipe;
}

std::vector<std::string> missing_dependencies(const std::vector<std::string>& names, const RecipeReader& read,
                                              const std::function<bool(const std::string&)>& has) {
    std::vector<std::string> out;
    std::set<std::string> seen;
    // Depth first, a package after its dependencies. `seen` also ends a cycle.
    const std::function<void(const std::string&, bool)> visit = [&](const std::string& name, bool wanted) {
        if (!seen.insert(name).second) {
            return;
        }
        if (const auto recipe = read(name)) {
            if (recipe->system) {
                return; // a library of the system isn't listed
            }
            for (const auto& dep : recipe->entry.dependencies) {
                const auto origin = recipe->origins.find(dep.name);
                if (!has(dep.name) && origin != recipe->origins.end()) {
                    visit(origin->second, true);
                }
            }
        }
        if (wanted) {
            out.push_back(name);
        }
    };
    for (const auto& name : names) {
        visit(name, false);
    }
    return out;
}

std::optional<std::string> conan_requirement(std::string_view text) {
    // "1.2.11@user/channel#revision"
    text = trim(text.substr(0, text.find_first_of("@#")));
    std::string out;
    if (!text.starts_with('[')) {
        const auto version = importer::semver_of(text);
        return version ? std::optional{"^" + *version} : std::nullopt;
    }
    if (!text.ends_with(']')) {
        return std::nullopt;
    }
    text = text.substr(1, text.size() - 2);
    text = text.substr(0, text.find(',')); // ", include_prerelease"
    if (text.contains("||")) {
        return std::nullopt;
    }
    for (const auto& part : split(text, ' ')) {
        out += (out.empty() ? "" : ", ") + part;
    }
    return VersionSet::parse_requirement(out) ? std::optional{out} : std::nullopt;
}

Result<Recipe> from_conan_recipe(const path& recipes_dir, const std::string& name,
                                 const std::optional<std::string>& version) {
    const auto dir = inside_checkout(recipes_dir, "recipes") / name;
    if (!fs::is_regular_file(dir / "config.yml")) {
        return fail("`{}` has no recipe `{}` (a directory with `config.yml`)", dir.parent_path().string(), name);
    }
    auto versions = conan_versions(dir / "config.yml");
    if (!versions) {
        return forward_error(versions);
    }
    Recipe recipe;
    const auto package = importer::package_name(name);
    if (!package) {
        return fail("the recipe `{}` has no name cx accepts", name);
    }
    recipe.name = *package;
    std::optional<std::pair<Version, std::string>> chosen;
    for (const auto& [text, _] : *versions) {
        const auto semver = importer::semver_of(text);
        const auto parsed = semver ? Version::parse(*semver) : Result<Version>{fail("no version")};
        if (version ? text == *version : parsed.has_value() && (!chosen || chosen->first < *parsed)) {
            chosen = {parsed.value_or(Version{}), text};
        }
    }
    if (!chosen) {
        return version
                   ? fail("the recipe `{}` has no version {}", name, *version)
                   : fail("the recipe `{}` has no version with a semver equivalent; choose one with `--version`", name);
    }
    const auto& text = chosen->second;
    const auto folder = dir / versions->find(text)->second;
    auto read = set_version(recipe, text)
                    .and_then([&] { return read_yaml(folder / "conandata.yml"); })
                    .and_then([&](const json::Value& data) { return conan_sources(recipe, data, text, folder); })
                    .and_then([&] { return keep_readable(recipe); })
                    .and_then([&] { return fs::read_file(folder / "conanfile.py"); })
                    .transform([&](const std::string& code) { Conanfile{recipe}.read(code); });
    if (!read) {
        return std::unexpected(std::move(read).error().with_context(std::format("recipe `{}`", name)));
    }
    if (fs::exists(folder / "CMakeLists.txt")) {
        recipe.notes.emplace_back("the recipe builds with a CMakeLists.txt of its own; use it as an overlay if "
                                  "upstream's doesn't work");
    }
    if (recipe.entry.targets.empty()) {
        recipe.entry.targets = importer::known_targets(name);
    }
    return recipe;
}

namespace {

/// Whether version text `a` is older than `b`. Releases come after pre-releases and after texts that are no version.
bool older(const std::string& a, const std::string& b) {
    const auto rank = [](const std::string& text) {
        const auto semver = importer::semver_of(text);
        const auto version = semver ? Version::parse(*semver) : Result<Version>{fail("no version")};
        // Upstream's own suffixes (OpenSSL's "1.1.1-w") aren't pre-releases.
        const bool early = std::ranges::any_of(std::array<std::string_view, 5>{"alpha", "beta", "rc", "pre", "dev"},
                                               [&](std::string_view word) { return text.contains(word); });
        return std::pair{!version ? 0 : early ? 1 : 2, version.value_or(Version{})};
    };
    const auto left = rank(a);
    const auto right = rank(b);
    return left.first != right.first ? left.first < right.first : left.second < right.second;
}

/// `https://github.com/<REPO>` of the first `vcpkg_from_github` in a portfile.
std::optional<std::string> port_repository(std::string_view portfile) {
    constexpr std::string_view kCall = "vcpkg_from_github(";
    const auto at = portfile.find(kCall);
    if (at == std::string_view::npos) {
        return std::nullopt;
    }
    const auto call = portfile.substr(at + kCall.size(), portfile.find(')', at) - at - kCall.size());
    const auto words = split(replace_all(replace_all(std::string{call}, "\r", " "), "\n", " "), ' ');
    const auto repo = std::ranges::find(words, "REPO");
    if (repo == words.end() || std::next(repo) == words.end() || std::next(repo)->contains('$')) {
        return std::nullopt;
    }
    return "https://github.com/" + *std::next(repo);
}

/// The first address in a conandata.yml, which its `sources` start with.
std::optional<std::string> first_source(std::string_view conandata) {
    const auto sources = conandata.find("sources:");
    const auto at = sources == std::string_view::npos ? sources : conandata.find("https://", sources);
    if (at == std::string_view::npos) {
        return std::nullopt;
    }
    return std::string{conandata.substr(at, conandata.find_first_of("\"' \r\n", at) - at)};
}

/// The string a Lua call starts with: `"text"`, `'text'` or `[[text]]`.
std::optional<std::string> lua_string(std::string_view text) {
    text = trim(text);
    if (text.starts_with("[[")) {
        const auto end = text.find("]]");
        return end == std::string_view::npos ? std::nullopt : std::optional{std::string{text.substr(2, end - 2)}};
    }
    if (text.empty() || (text.front() != '"' && text.front() != '\'')) {
        return std::nullopt;
    }
    std::string out;
    for (std::size_t i = 1; i < text.size(); ++i) {
        if (text[i] == text.front()) {
            return out;
        }
        if (text[i] == '\\' && i + 1 < text.size()) {
            ++i;
        }
        out += text[i];
    }
    return std::nullopt;
}

} // namespace

Result<RecipeSummary> summarize_vcpkg_port(const path& port) {
    return fs::read_file(port / "vcpkg.json")
        .and_then([](const std::string& text) { return json::parse(text); })
        .transform([&](const json::Value& manifest) {
            RecipeSummary out{.name = port.filename().string(),
                              .version = port_version(manifest).value_or(""),
                              .description = port_description(manifest).value_or("")};
            if (auto homepage = member(manifest, "homepage")) {
                out.urls.push_back(std::move(*homepage));
            }
            if (auto repository = port_repository(fs::read_file(port / "portfile.cmake").value_or(""))) {
                out.urls.push_back(std::move(*repository));
            }
            out.library = !out.name.starts_with("vcpkg-"); // vcpkg's own CMake helpers
            return out;
        });
}

Result<RecipeSummary> summarize_conan_recipe(const path& recipe) {
    return conan_versions(recipe / "config.yml")
        .and_then([&](const std::map<std::string, std::string>& versions) -> Result<RecipeSummary> {
            if (versions.empty()) {
                return fail("`{}` has no version", recipe.string());
            }
            const auto newest = std::ranges::max_element(versions, older, [](const auto& item) { return item.first; });
            return fs::read_file(recipe / newest->second / "conanfile.py").transform([&](const std::string& code) {
                Recipe read;
                Conanfile{read}.read(code);
                RecipeSummary out{.name = recipe.filename().string(),
                                  .version = newest->first,
                                  .description = read.entry.description.value_or("")};
                if (read.entry.homepage) {
                    out.urls.push_back(std::move(*read.entry.homepage));
                }
                if (auto source = first_source(fs::read_file(recipe / newest->second / "conandata.yml").value_or(""))) {
                    out.urls.push_back(std::move(*source));
                }
                out.library = !code.contains("package_type = \"application\"");
                return out;
            });
        });
}

Result<RecipeSummary> summarize_xmake_package(const path& package) {
    return fs::read_file(package / "xmake.lua").transform([&](const std::string& code) {
        RecipeSummary out{.name = package.filename().string()};
        const auto offer = [&](std::string version) {
            // "git:1.2" is version 1.2 from the source with the alias `git`.
            version.erase(0, version.find(':') + 1);
            if (out.version.empty() || older(out.version, version)) {
                out.version = std::move(version);
            }
        };
        for (const auto part : code | std::views::split('\n')) {
            const std::string_view whole{part.begin(), part.end()};
            const auto line = trim(whole);
            if (line.starts_with("on_install(")) {
                break; // what follows may hold the text of an xmake.lua for the library
            }
            const auto open = line.find('(');
            if (open == std::string_view::npos) {
                continue;
            }
            const auto call = line.substr(0, open);
            auto value = lua_string(line.substr(open + 1));
            if (!value) {
                continue;
            }
            if (call == "set_description") {
                out.description = std::move(*value);
            } else if (call == "set_homepage") {
                out.urls.insert(out.urls.begin(), std::move(*value));
            } else if (call == "add_urls" || call == "set_urls") {
                out.urls.push_back(std::move(*value));
            } else if (call == "set_kind" && whole.starts_with("    set_kind")) {
                out.library = *value == "library";
            } else if (call == "add_versions") {
                offer(std::move(*value));
            } else if (call == "add_versionfiles" && path{*value}.filename() == *value) {
                const auto list = fs::read_file(package / *value).value_or("");
                for (const auto& entry : split(list, '\n')) {
                    if (const auto word = entry.substr(0, entry.find(' ')); !word.empty()) {
                        offer(word);
                    }
                }
            }
        }
        return out;
    });
}

} // namespace cx::registry

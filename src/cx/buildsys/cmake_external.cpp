/**
 * @file cmake_external.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Reading plain CMake dependencies' usage requirements from CMake's file API.
 */
#include "cx/buildsys/cmake_external.hpp"

#include "cx/support/fs.hpp"

#include <algorithm>
#include <cstddef>
#include <format>
#include <map>
#include <optional>
#include <ranges>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace cx::cmake_external {
namespace {

using std::filesystem::path;

/// The string of `key` in an object, or "".
std::string string_of(const json::Value& value, std::string_view key) {
    const auto* found = value.find(key);
    return found != nullptr && found->as_string() != nullptr ? *found->as_string() : std::string{};
}

/// The array of `key` in an object (empty when missing).
const json::Array& array_of(const json::Value& value, std::string_view key) {
    static const json::Array none;
    const auto* found = value.find(key);
    return found != nullptr && found->as_array() != nullptr ? *found->as_array() : none;
}

/// The first compile group of a target: the probe has one source.
const json::Value& compile_group(const json::Value& target) {
    static const json::Value none;
    const auto& groups = array_of(target, "compileGroups");
    return groups.empty() ? none : groups.front();
}

std::vector<std::string> fragments(const json::Array& items, Shell shell, std::string_view role = {}) {
    std::vector<std::string> out;
    for (const auto& item : items) {
        if (!role.empty() && string_of(item, "role") != role) {
            continue;
        }
        const auto words = split_fragment(string_of(item, "fragment"), shell);
        out.insert(out.end(), words.begin(), words.end());
    }
    return out;
}

/// The flags of a target's link line. CMake lists the language's flags first, as a fragment of their
/// own, also for MSVC, whose rules never pass them to link.exe (which takes `/MT` for a mistake).
std::vector<std::string> link_flags(const json::Value& target, Shell shell, bool msvc) {
    static const json::Value none;
    const auto* link = target.find("link");
    auto items = array_of(link != nullptr ? *link : none, "commandFragments");
    std::erase_if(items, [](const json::Value& item) { return string_of(item, "role") != "flags"; });
    if (msvc && !items.empty()) {
        const auto compile = fragments(array_of(compile_group(target), "compileCommandFragments"), shell);
        const auto first = split_fragment(string_of(items.front(), "fragment"), shell);
        if (!first.empty() && std::ranges::contains(compile, first.front())) {
            items.erase(items.begin());
        }
    }
    return fragments(items, shell);
}

/// The words of `probe` that `base` doesn't have (each of base's words cancels one).
template <typename T>
std::vector<T> minus(std::vector<T> probe, const std::vector<T>& base) {
    for (const auto& word : base) {
        if (const auto it = std::ranges::find(probe, word); it != probe.end()) {
            probe.erase(it);
        }
    }
    return probe;
}

Result<json::Value> load(const path& file) {
    return fs::read_file(file).and_then([](const std::string& text) { return json::parse(text); });
}

} // namespace

std::string probe_target(std::string_view package) { return std::format("{}_{}", kBaseProbe, to_identifier(package)); }

Result<void> request(const path& build_dir) {
    for (const auto* kind : {"codemodel-v2", "toolchains-v1"}) {
        const auto query = build_dir / ".cmake" / "api" / "v1" / "query" / kind;
        if (!fs::exists(query)) {
            if (auto written = fs::write_file(query, ""); !written) {
                return written;
            }
        }
    }
    return {};
}

bool is_standard_flag(std::string_view flag) {
    return flag.starts_with("-std=") || flag.starts_with("-std:") || flag.starts_with("/std:");
}

std::vector<std::vector<std::string>> link_items(const std::vector<std::string>& words) {
    static constexpr std::string_view kWithArgument[] = {"-framework", "-weak_framework", "-needed_framework",
                                                         "-Xlinker"};
    std::vector<std::vector<std::string>> out;
    for (std::size_t i = 0; i < words.size(); ++i) {
        out.push_back({words[i]});
        if (std::ranges::contains(kWithArgument, std::string_view{words[i]}) && i + 1 < words.size()) {
            out.back().push_back(words[++i]);
        }
        // `-Xlinker -weak_framework -Xlinker Metal`: the linker's option and its name are one item, too.
        if (words[i] != "-Xlinker" && out.back().front() == "-Xlinker" &&
            std::ranges::contains(kWithArgument, std::string_view{words[i]}) && i + 2 < words.size() &&
            words[i + 1] == "-Xlinker") {
            out.back().insert(out.back().end(), {words[i + 1], words[i + 2]});
            i += 2;
        }
    }
    return out;
}

namespace {

/// Windows' rules (`CommandLineToArgvW`): backslashes are literal unless a double quote follows them;
/// then each pair is one backslash, and an odd one escapes the quote.
std::vector<std::string> split_windows(std::string_view fragment) {
    std::vector<std::string> out;
    std::string word;
    bool in_word = false;
    bool quoted = false;
    for (std::size_t i = 0; i < fragment.size(); ++i) {
        const char c = fragment[i];
        if (c == '\\') {
            std::size_t n = 0;
            while (i < fragment.size() && fragment[i] == '\\') {
                ++n;
                ++i;
            }
            in_word = true;
            if (i < fragment.size() && fragment[i] == '"') {
                word.append(n / 2, '\\');
                if (n % 2 == 1) {
                    word += '"';
                } else {
                    quoted = !quoted;
                }
            } else {
                word.append(n, '\\');
                --i;
            }
        } else if (c == '"') {
            quoted = !quoted;
            in_word = true;
        } else if (!quoted && (c == ' ' || c == '\t' || c == '\n')) {
            if (in_word) {
                out.push_back(std::move(word));
                word.clear();
                in_word = false;
            }
        } else {
            word += c;
            in_word = true;
        }
    }
    if (in_word) {
        out.push_back(std::move(word));
    }
    return out;
}

} // namespace

std::vector<std::string> split_fragment(std::string_view fragment, Shell shell) {
    if (shell == Shell::Windows) {
        return split_windows(fragment);
    }
    std::vector<std::string> out;
    std::string word;
    bool in_word = false;
    char quote = 0;
    for (std::size_t i = 0; i < fragment.size(); ++i) {
        const char c = fragment[i];
        if (quote != 0) {
            if (c == quote) {
                quote = 0;
            } else if (c == '\\' && quote == '"' && i + 1 < fragment.size()) {
                word += fragment[++i];
            } else {
                word += c;
            }
        } else if (c == '"' || c == '\'') {
            quote = c;
            in_word = true;
        } else if (c == '\\' && i + 1 < fragment.size()) {
            word += fragment[++i];
            in_word = true;
        } else if (c == ' ' || c == '\t' || c == '\n') {
            if (in_word) {
                out.push_back(std::move(word));
                word.clear();
                in_word = false;
            }
        } else {
            word += c;
            in_word = true;
        }
    }
    if (in_word) {
        out.push_back(std::move(word));
    }
    return out;
}

Usage difference(const json::Value& probe, const json::Value& base, const path& build_dir, Shell shell,
                 const std::set<std::string>& built) {
    Usage out;
    const auto& group = compile_group(probe);
    const auto& base_group = compile_group(base);
    for (const auto& inc : array_of(group, "includes")) {
        const auto* system = inc.find("isSystem");
        out.includes.push_back(
            {.dir = path{string_of(inc, "path")}, .system = system != nullptr && system->as_bool().value_or(false)});
    }
    std::vector<std::string> base_defines;
    for (const auto& d : array_of(base_group, "defines")) {
        base_defines.push_back(string_of(d, "define"));
    }
    for (const auto& d : array_of(group, "defines")) {
        if (auto define = string_of(d, "define"); !std::ranges::contains(base_defines, define)) {
            out.defines.push_back(std::move(define));
        }
    }
    for (auto& flag : minus(fragments(array_of(group, "compileCommandFragments"), shell),
                            fragments(array_of(base_group, "compileCommandFragments"), shell))) {
        if (!is_standard_flag(flag)) {
            out.flags.push_back(std::move(flag));
        }
    }
    const auto* link = probe.find("link");
    const auto* base_link = base.find("link");
    static const json::Value none;
    const auto& link_value = link != nullptr ? *link : none;
    const auto& base_link_value = base_link != nullptr ? *base_link : none;
    for (auto& item : minus(link_items(fragments(array_of(link_value, "commandFragments"), shell, "libraries")),
                            link_items(fragments(array_of(base_link_value, "commandFragments"), shell, "libraries")))) {
        // Windows: a bare name the build tree doesn't make is a library for the linker to search (`bcrypt.lib`).
        const bool searched = shell == Shell::Windows && item.size() == 1 &&
                              item.front().find_first_of("/\\:") == std::string::npos && !built.contains(item.front());
        if (item.size() > 1 || item.front().starts_with('-') || searched) {
            out.link_items.insert(out.link_items.end(), item.begin(), item.end());
        } else {
            const path file{item.front()};
            out.libraries.push_back(file.is_absolute() ? file : (build_dir / file).lexically_normal());
        }
    }
    for (auto& item : minus(link_items(fragments(array_of(link_value, "commandFragments"), shell, "flags")),
                            link_items(fragments(array_of(base_link_value, "commandFragments"), shell, "flags")))) {
        out.link_items.insert(out.link_items.end(), item.begin(), item.end());
    }
    return out;
}

namespace {

/// The latest file-API reply of a build tree, and every target of its first configuration.
struct Codemodel {
    path dir;
    json::Value index;
    /** The top directory of the sources. */
    path source;
    std::vector<std::pair<std::string, json::Value>> targets;
};

/// The latest file-API reply of a build tree: its index, and the probes' target objects by name.
struct Reply {
    path dir;
    json::Value index;
    std::map<std::string, json::Value> probes;
    /** Every other target's artifacts, relative to the build tree, `/`-separated. */
    std::set<std::string> artifacts;
};

Result<Codemodel> load_codemodel(const path& build_dir) {
    Codemodel out{.dir = build_dir / ".cmake" / "api" / "v1" / "reply", .index = {}, .source = {}, .targets = {}};
    auto files = fs::list_files(out.dir, false);
    if (!files) {
        return fail("CMake wrote no file-API reply in `{}`", out.dir.string());
    }
    std::optional<path> index;
    for (const auto& file : *files) {
        const auto name = file.filename().string();
        if (name.starts_with("index-") && name.ends_with(".json") && (!index || name > index->filename().string())) {
            index = file;
        }
    }
    if (!index) {
        return fail("CMake wrote no file-API index in `{}`", out.dir.string());
    }
    auto index_json = load(*index);
    if (!index_json) {
        return forward_error(index_json);
    }
    out.index = std::move(*index_json);
    const auto* replies = out.index.find("reply");
    const auto* codemodel = replies != nullptr ? replies->find("codemodel-v2") : nullptr;
    if (codemodel == nullptr) {
        return fail("CMake's file-API reply in `{}` has no codemodel", out.dir.string());
    }
    auto model = load(out.dir / string_of(*codemodel, "jsonFile"));
    if (!model) {
        return forward_error(model);
    }
    const auto& configurations = array_of(*model, "configurations");
    if (configurations.empty()) {
        return fail("CMake's codemodel in `{}` has no configuration", out.dir.string());
    }
    if (const auto* paths = model->find("paths")) {
        out.source = string_of(*paths, "source");
    }
    for (const auto& t : array_of(configurations.front(), "targets")) {
        auto target = load(out.dir / string_of(t, "jsonFile"));
        if (!target) {
            return forward_error(target);
        }
        out.targets.emplace_back(string_of(t, "name"), std::move(*target));
    }
    return out;
}

Result<Reply> load_reply(const path& build_dir) {
    auto model = load_codemodel(build_dir);
    if (!model) {
        return forward_error(model);
    }
    Reply out{.dir = std::move(model->dir), .index = std::move(model->index), .probes = {}, .artifacts = {}};
    for (auto& [name, target] : model->targets) {
        if (name.starts_with(kBaseProbe)) {
            out.probes.emplace(name, std::move(target));
        } else {
            for (const auto& artifact : array_of(target, "artifacts")) {
                out.artifacts.insert(path{string_of(artifact, "path")}.generic_string());
            }
        }
    }
    if (!out.probes.contains(std::string{kBaseProbe})) {
        return fail("CMake's codemodel in `{}` has no `{}` target", out.dir.string(), kBaseProbe);
    }
    return out;
}

} // namespace

Result<std::map<std::string, Usage>> read(const path& build_dir, const std::vector<std::string>& packages) {
    auto reply = load_reply(build_dir);
    if (!reply) {
        return forward_error(reply);
    }
    const auto& base = reply->probes.find(std::string{kBaseProbe})->second;
    std::map<std::string, Usage> out;
    for (const auto& package : packages) {
        const auto probe = reply->probes.find(probe_target(package));
        if (probe == reply->probes.end()) {
            return fail("CMake's codemodel in `{}` has no `{}` target", reply->dir.string(), probe_target(package));
        }
        out.emplace(package, difference(probe->second, base, build_dir, kHostShell, reply->artifacts));
    }
    return out;
}

Result<BuiltLibraries> libraries_of(const path& build_dir, const path& sources) {
    return load_codemodel(build_dir).transform([&](const Codemodel& model) {
        BuiltLibraries out;
        for (const auto& [name, target] : model.targets) {
            const auto type = string_of(target, "type");
            const auto* paths = target.find("paths");
            if (paths == nullptr || (type != "STATIC_LIBRARY" && type != "SHARED_LIBRARY")) {
                continue;
            }
            const path declared{string_of(*paths, "source")};
            const auto dir = (declared.is_absolute() ? declared : model.source / declared).lexically_normal();
            const auto relative = dir.lexically_relative(sources.lexically_normal());
            if (relative.empty() || *relative.begin() == "..") {
                continue;
            }
            for (const auto& artifact : array_of(target, "artifacts")) {
                const path file{string_of(artifact, "path")};
                const auto built = (file.is_absolute() ? file : build_dir / file).lexically_normal();
                if (!fs::exists(built)) {
                    continue; // nothing needed it
                }
                if (type == "SHARED_LIBRARY") {
                    out.shared.push_back(name);
                    break;
                }
                out.archives.push_back(built);
            }
        }
        return out;
    });
}

Result<BuildStep> build_step(const path& build_dir, const std::map<std::string, Usage>& usages) {
    auto reply = load_reply(build_dir);
    if (!reply) {
        return forward_error(reply);
    }
    BuildStep out;
    for (const auto& [package, usage] : usages) {
        const auto name = probe_target(package);
        const auto probe = reply->probes.find(name);
        if (probe == reply->probes.end()) {
            return fail("CMake's codemodel in `{}` has no `{}` target", reply->dir.string(), name);
        }
        // A target CMake builds first (a library, an external project's steps), or a library file
        // that only exists once CMake has built it.
        const bool built_here = std::ranges::any_of(usage.libraries, [&](const path& lib) {
            const auto relative = lib.lexically_relative(build_dir);
            return !relative.empty() && relative.begin()->string() != "..";
        });
        if (!array_of(probe->second, "dependencies").empty() || built_here) {
            out.targets.push_back(name);
        }
    }
    // CMake's own Ninja files are run directly: `cmake --build` only starts the same Ninja, later.
    if (const auto cache = fs::read_file(build_dir / "CMakeCache.txt")) {
        std::string generator;
        std::string program;
        for (const auto part : *cache | std::views::split('\n')) {
            std::string_view line{part.begin(), part.end()};
            if (line.ends_with('\r')) {
                line.remove_suffix(1);
            }
            const auto colon = line.find(':');
            const auto equals = line.find('=');
            if (colon == std::string_view::npos || equals == std::string_view::npos || equals < colon) {
                continue;
            }
            const auto key = line.substr(0, colon);
            if (key == "CMAKE_GENERATOR") {
                generator = line.substr(equals + 1);
            } else if (key == "CMAKE_MAKE_PROGRAM") {
                program = line.substr(equals + 1);
            }
        }
        if (generator == "Ninja" && !program.empty() && fs::exists(program)) {
            out.ninja = path{program};
        }
    }
    return out;
}

Result<Toolchain> read_toolchain(const path& build_dir) {
    auto reply = load_reply(build_dir);
    if (!reply) {
        return forward_error(reply);
    }
    Toolchain out;
    bool msvc = false;
    const auto language_of = [](std::string_view name) -> std::optional<Language> {
        if (name == "CXX") {
            return Language::Cxx;
        }
        if (name == "C") {
            return Language::C;
        }
        return std::nullopt;
    };
    const auto* replies = reply->index.find("reply");
    if (const auto* toolchains = replies != nullptr ? replies->find("toolchains-v1") : nullptr) {
        auto object = load(reply->dir / string_of(*toolchains, "jsonFile"));
        if (!object) {
            return forward_error(object);
        }
        for (const auto& t : array_of(*object, "toolchains")) {
            const auto name = string_of(t, "language");
            const auto language = language_of(name);
            const auto* compiler = t.find("compiler");
            if ((name == "CUDA" || name == "HIP") && compiler != nullptr) {
                out.gpu[name].compiler = string_of(*compiler, "path");
                out.gpu[name].id = string_of(*compiler, "id");
            }
            if (language && compiler != nullptr && !string_of(*compiler, "path").empty()) {
                out.compilers[*language] = string_of(*compiler, "path");
                msvc = msvc || string_of(*compiler, "id") == "MSVC";
            }
        }
    }
    const auto& base = reply->probes.find(std::string{kBaseProbe})->second;
    const auto add_group = [&](const json::Value& target) {
        const auto& group = compile_group(target);
        const auto language = language_of(string_of(group, "language"));
        if (language) {
            // A target's standard is its own (the probe has none, so CMake chose one for it).
            auto flags = fragments(array_of(group, "compileCommandFragments"), kHostShell);
            std::erase_if(flags, [](const std::string& f) { return is_standard_flag(f); });
            out.compile_flags[*language] = std::move(flags);
        }
        return group;
    };
    const auto& group = add_group(base);
    if (const auto c = reply->probes.find(std::string{kCProbe}); c != reply->probes.end()) {
        add_group(c->second);
    }
    for (const auto& d : array_of(group, "defines")) {
        out.defines.push_back(string_of(d, "define"));
    }
    for (const auto& inc : array_of(group, "includes")) {
        const auto* system = inc.find("isSystem");
        out.includes.push_back(
            {.dir = path{string_of(inc, "path")}, .system = system != nullptr && system->as_bool().value_or(false)});
    }
    out.executable_link_flags = link_flags(base, kHostShell, msvc);
    const auto shared = reply->probes.find(std::string{kSharedProbe});
    out.shared_libraries = shared != reply->probes.end() && string_of(shared->second, "type") == "SHARED_LIBRARY";
    if (out.shared_libraries) {
        out.shared_link_flags = link_flags(shared->second, kHostShell, msvc);
    }
    // The GPU probes' flags; a target's GPU standard is its own.
    for (const auto& [language, probe] : {std::pair{"CUDA", "cx_probe__cuda"}, std::pair{"HIP", "cx_probe__hip"}}) {
        if (const auto it = reply->probes.find(probe); it != reply->probes.end()) {
            auto flags = fragments(array_of(compile_group(it->second), "compileCommandFragments"), kHostShell);
            std::erase_if(flags, [](const std::string& f) { return is_standard_flag(f); });
            out.gpu[language].flags = std::move(flags);
        }
    }
    const auto name = string_of(base, "nameOnDisk");
    out.executable_suffix = name.size() > kBaseProbe.size() ? name.substr(kBaseProbe.size()) : std::string{};
    return out;
}

} // namespace cx::cmake_external

/**
 * @file index_check.cpp
 *
 * @copyright Copyright (C) 2027 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief `cx index check`: building one version as its users will; index_batch.cpp checks many.
 *
 * A program that includes a header uses nothing of a static library, so its linker takes nothing out of it and
 * never misses a symbol. The check therefore links again, and names one symbol of every object as undefined: the
 * linker then needs them all. CMake's `LINK_LIBRARY:WHOLE_ARCHIVE` would do the same, but only with the CMake
 * backend, whose build tree would compile everything again; and it puts the package where it always finds its
 * dependencies, while this keeps the order of libraries that a user's build has.
 */
#include "cx/commands/index_tools.hpp"

#include "cx/buildsys/cmake_external.hpp"
#include "cx/buildsys/provision.hpp"
#include "cx/commands/index_container.hpp"
#include "cx/commands/index_files.hpp"
#include "cx/formats/signing.hpp"
#include "cx/formats/toml.hpp"
#include "cx/project/manifest.hpp"
#include "cx/registry/source_scan.hpp"
#include "cx/support/fs.hpp"
#include "cx/support/process.hpp"
#include "cx/support/term.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <format>
#include <map>
#include <print>
#include <ranges>
#include <set>
#include <utility>

namespace cx::index_tools {
namespace {

using registry::IndexVersion;
using std::filesystem::path;

/** The features a build of the check asks for, as the rest of its dependency's table. */
struct FeatureSet {
    std::string_view label;
    std::string keys;
};

/// The feature sets to build: the default ones, and with `feature_sets` also none and all of them.
std::vector<FeatureSet> feature_sets(const CheckOptions& options, const IndexVersion& entry) {
    std::vector<FeatureSet> out{{.label = "its default features", .keys = ""}};
    std::string all;
    for (const auto& [feature, _] : entry.features) {
        if (feature != "default") {
            all += (all.empty() ? "" : ", ") + toml::quote(feature);
        }
    }
    if (options.feature_sets && !all.empty()) {
        out.push_back({.label = "no features", .keys = ", default-features = false"});
        out.push_back({.label = "all features", .keys = std::format(", features = [{}]", all)});
    }
    return out;
}

/// The last component of a file name, without an object file's extension: "/b/x.a(foo.c.o)" is "foo.c".
std::string source_name(std::string_view text) {
    if (const auto member = text.rfind('('); member != std::string_view::npos && text.ends_with(')')) {
        text = text.substr(member + 1, text.size() - member - 2);
    }
    if (const auto slash = text.find_last_of("/\\"); slash != std::string_view::npos) {
        text.remove_prefix(slash + 1);
    }
    for (std::string_view extension : {".o", ".obj"}) {
        if (text.ends_with(extension)) {
            text.remove_suffix(extension.size());
            break;
        }
    }
    return std::string{text};
}

/// Removes `:12` from the end.
std::string_view without_line(std::string_view text) {
    const auto colon = text.rfind(':');
    const bool number =
        colon != std::string_view::npos && colon + 1 < text.size() &&
        std::ranges::all_of(text.substr(colon + 1), [](unsigned char c) { return std::isdigit(c) != 0; });
    return number ? text.substr(0, colon) : text;
}

std::string_view trim(std::string_view text) {
    const auto first = text.find_first_not_of(" \t\r");
    return first == std::string_view::npos ? std::string_view{}
                                           : text.substr(first, text.find_last_not_of(" \t\r") + 1 - first);
}

/// One check: a temporary directory with a registry cache and the program's project.
class Checker {
public:
    Checker(const CheckOptions& options, TempDir temp, path self)
        : options_(options), temp_(std::move(temp)), self_(std::move(self)) {}

    Result<bool> run();

private:
    const CheckOptions& options_;
    TempDir temp_;
    path self_;
    std::string url_;
    IndexVersion entry_;
    path sources_;
    std::optional<std::string> header_;
    std::optional<Container> container_;
    /** The libraries the program lists besides the package: what the entry depends on. */
    std::vector<registry::IndexDependency> listed_;
    int listed_standard_ = 0;
    /** The package's libraries are MSVC's (`.lib`). */
    bool msvc_ = false;

    [[nodiscard]] path caches() const { return temp_.dir() / "registry"; }
    [[nodiscard]] path project() const { return temp_.dir() / "check"; }
    [[nodiscard]] path symbols_file() const { return temp_.dir() / "symbols.rsp"; }

    /** What a build was asked to be. */
    struct Program {
        const FeatureSet& features;
        /** Takes every object of the package's libraries. */
        bool whole = false;
        /** Lists the package's dependencies too. */
        bool dependencies = false;
    };
    struct Ran {
        bool ok = false;
        /** Everything it printed, if it was kept. */
        std::string output;
    };

    Result<registry::Index> open();
    Result<void> write(const Program& program);
    Result<Ran> cx(const std::vector<std::string>& arguments, bool show, bool inside);
    Result<Ran> build(const std::string& profile, bool show);
    Result<bool> link(const FeatureSet& features, const std::string& profile, bool first);
    Result<std::vector<std::string>> package_symbols(const std::string& profile);
    void find_dependencies(registry::Index& index);
    void explain(const std::string& output) const;
};

Result<registry::Index> Checker::open() {
    std::vector<signing::PublicKey> keys;
    for (const auto& text : options_.keys) {
        auto key = signing::parse_public_key(text);
        if (!key) {
            return forward_error(key);
        }
        keys.push_back(*key);
    }
    auto url = options_.registry ? Result<std::string>{*options_.registry}
                                 : fs::absolute(options_.index).transform([](const path& dir) {
                                       return dir.lexically_normal().generic_string();
                                   });
    if (!url) {
        return forward_error(url);
    }
    url_ = std::move(*url);
    return registry::Index::open(url_, "index-check", {}, std::move(keys), std::nullopt, caches());
}

/// Writes the project: a program that uses the package (its main has parameters, as SDL 2 needs: on Windows, its
/// header renames main), and with `dependencies` lists theirs itself.
Result<void> Checker::write(const Program& program) {
    const bool c = entry_.language == "c";
    const int standard =
        std::max({c ? 11 : 17, entry_.public_standard().value_or(0), program.dependencies ? listed_standard_ : 0});
    std::string manifest = std::format("[package]\nname = \"cx-index-check\"\nversion = \"0.0.0\"\nlanguage = \"{}\"\n"
                                       "standard = {}\n\n[dependencies]\n{} = {{ version = \"={}\", registry = "
                                       "\"index-check\"{} }}\n",
                                       c ? "c" : "c++", standard, toml::format_key(options_.name), options_.version,
                                       program.features.keys);
    if (program.dependencies) {
        for (const auto& dep : listed_) {
            std::string features;
            for (const auto& feature : dep.features) {
                features += (features.empty() ? "" : ", ") + toml::quote(feature);
            }
            manifest += std::format("{} = {{ version = {}, registry = \"index-check\"{}{} }}\n",
                                    toml::format_key(dep.name), toml::quote(dep.requirement),
                                    features.empty() ? "" : std::format(", features = [{}]", features),
                                    dep.default_features ? "" : ", default-features = false");
        }
    }
    if (program.whole) {
        manifest += std::format("\n[build]\nlink-flags = [{}]\n", toml::quote("@" + symbols_file().generic_string()));
    }
    const auto source = (header_ ? std::format("#include <{}>\n\n", *header_) : std::string{}) +
                        "int main(int argc, char** argv) {\n    (void)argc;\n    (void)argv;\n    return 0;\n}\n";
    return fs::write_file(project() / "cx.toml", manifest).and_then([&] {
        return fs::write_file(project() / "src" / (c ? "main.c" : "main.cpp"), source);
    });
}

/// Runs cx in the project. Its output is shown, or kept, or both when it has to be read afterwards.
Result<Checker::Ran> Checker::cx(const std::vector<std::string>& arguments, bool show, bool inside) {
    std::vector<std::pair<std::string, std::string>> env{{"CX_REGISTRY_INDEX_CHECK", url_},
                                                         {"CX_REGISTRY_CACHE", caches().string()},
                                                         {"CX_ARTIFACT_CACHE", "false"},
                                                         {"CX_ARTIFACT_STORE", ""},
                                                         {"CX_VENDOR", ""}};
    Ran ran;
    const auto keep = [&](std::string_view text) {
        ran.output += text;
        if (show) {
            std::print(stderr, "{}", text);
        }
    };
    std::vector<std::string> argv{self_.string()};
    argv.insert(argv.end(), arguments.begin(), arguments.end());
    process::Options how{.cwd = project()};
    if (inside) {
        const auto home = temp_.dir() / "home";
        env.insert(env.end(), {{"HOME", home.string()},
                               {"CX_HOME", (home / "cx").string()},
                               {"CX_CMAKE", "system"},
                               {"CX_NINJA", "system"},
                               {"CX_OFFLINE", "1"}});
        for (const std::string name : {"CC", "CXX"}) {
            // A name is looked up in there; a path of this machine would mean nothing.
            if (const char* value = std::getenv(name.c_str());
                value != nullptr && !std::string_view{value}.contains('/')) {
                env.emplace_back(name, value);
            }
        }
        ContainerRun run{.cx = self_,
                         .arguments = arguments,
                         .cwd = project(),
                         .writable = {project(), home},
                         .readable = {caches(), symbols_file()},
                         .env = std::move(env),
                         .user = process::user_and_group()};
        if (!options_.registry) {
            run.readable.emplace_back(url_);
        }
        argv = container_command(*container_, run);
    } else {
        for (const auto& variable : options_.hidden_variables) {
            env.emplace_back(variable, "");
        }
        how.env = std::move(env);
    }
    // Straight to the terminal when nothing has to be read: a progress bar needs one.
    if (show && !inside) {
        how.stdout_to_stderr = true;
    } else {
        how.on_output = keep;
    }
    return process::run(argv, how).transform([&](const process::Output& out) {
        ran.ok = out.ok();
        return std::move(ran);
    });
}

Result<Checker::Ran> Checker::build(const std::string& profile, bool show) {
    if (container_) {
        // Outside, cx may use the network: it gets the sources that the lockfile names.
        auto fetched = cx({"-q", "fetch"}, true, false);
        if (!fetched || !fetched->ok) {
            return fetched;
        }
    }
    std::vector<std::string> arguments{"build", "--profile", profile};
    if (options_.target) {
        arguments.insert(arguments.end(), {"--target", *options_.target});
    }
    if (options_.build_jobs) {
        arguments.insert(arguments.end(), {"--jobs", std::to_string(*options_.build_jobs)});
    }
    return cx(arguments, show, container_.has_value());
}

/// A symbol of every object in the package's own static libraries, which the last build made.
Result<std::vector<std::string>> Checker::package_symbols(const std::string& profile) {
    auto output = project() / "target";
    if (options_.target) {
        output /= *options_.target;
    }
    output /= profile;
    cmake_external::BuiltLibraries built;
    if (entry_.cx_package) {
        const auto id = to_identifier(options_.name);
        if (const auto files = fs::list_files(output, true)) {
            for (const auto& file : *files) {
                const auto name = file.filename().string();
                if (name == "lib" + id + ".a" || name == id + ".lib" || name == "libcx_" + id + ".a" ||
                    name == "cx_" + id + ".lib") {
                    built.archives.push_back(file);
                }
            }
        }
    } else {
        // The Ninja backend's project for CMake dependencies, else CMake's own build tree.
        const auto shim = output / "cx-ninja" / "cmake-deps" / "build";
        auto found = cmake_external::libraries_of(fs::exists(shim) ? shim : output / "build", sources_);
        if (!found) {
            return forward_error(found);
        }
        built = std::move(*found);
    }
    for (const auto& name : built.shared) {
        term::warn(std::format("`{}` builds the shared library `{}`, which programs need to find when they run; an "
                               "option such as `BUILD_SHARED_LIBS = \"OFF\"` usually makes it a static one",
                               options_.name, name));
    }
    std::vector<std::vector<ar::Symbol>> indexes;
    for (const auto& archive : built.archives) {
        auto symbols = fs::read_file(archive).and_then(ar::symbols);
        if (!symbols) {
            return std::unexpected(
                std::move(symbols).error().with_context(std::format("could not read `{}`", archive.string())));
        }
        indexes.push_back(std::move(*symbols));
        msvc_ = archive.extension() == ".lib";
    }
    return pulling_symbols(indexes);
}

/// Says what a failed link is missing, or shows what the linker said.
void Checker::explain(const std::string& output) const {
    const auto missing = undefined_symbols(output);
    if (missing.empty()) {
        std::print(stderr, "{}", output);
        return;
    }
    constexpr std::size_t kMost = 20;
    std::string text = std::format("`{}` has undefined symbols:", options_.name);
    for (const auto& symbol : missing | std::views::take(kMost)) {
        std::string users;
        for (const auto& user : symbol.users) {
            users += (users.empty() ? "" : ", ") + user;
        }
        text += std::format("\n  {}{}", symbol.name, users.empty() ? "" : std::format(" (used in {})", users));
    }
    if (missing.size() > kMost) {
        text += std::format("\n  and {} more", missing.size() - kMost);
    }
    if (entry_.overlay.contains("CMakeLists.txt")) {
        text += std::format("\n  help: a source file may be missing from overlays/{}/{}/CMakeLists.txt",
                            package_file_name(options_.name), registry::revision_label(entry_));
    }
    term::warn(text);
}

/// Links all of the package, and once more with its dependencies listed in the program.
Result<bool> Checker::link(const FeatureSet& features, const std::string& profile, bool first) {
    if (entry_.link_all == false) {
        return true;
    }
    const bool required = options_.link_all || entry_.overlay.contains("CMakeLists.txt");
    const bool with_dependencies = first && !listed_.empty();
    if (!required && !with_dependencies) {
        return true;
    }
    auto symbols = package_symbols(profile);
    if (!symbols) {
        if (required) {
            return forward_error(symbols);
        }
        symbols = std::vector<std::string>{};
    }
    bool whole = !symbols->empty();
    if (whole) {
        std::string list;
        for (const auto& symbol : *symbols) {
            // MSVC's linker reads the file itself; elsewhere the compiler does, and hands the option on.
            list += (msvc_ ? "/INCLUDE:" : "-Wl,-u,") + symbol + "\n";
        }
        auto ran = fs::write_file(symbols_file(), list)
                       .and_then([&] { return write({.features = features, .whole = true}); })
                       .and_then([&] {
                           term::status("Linking", "every object of {} v{}", options_.name, options_.version);
                           return build(profile, false);
                       });
        if (!ran) {
            return forward_error(ran);
        }
        if (!ran->ok && required) {
            explain(ran->output);
            term::note(std::format("if `{}` leaves a symbol for its users to define, say so in its entry: `link-all = "
                                   "false   # why`",
                                   options_.name));
            return false;
        }
        // Without an overlay's list of sources, upstream may have objects that nobody links: not a mistake.
        whole = ran->ok;
    }
    if (!with_dependencies) {
        return true;
    }
    auto ran = write({.features = features, .whole = whole, .dependencies = true}).and_then([&] {
        term::status("Linking", "{} v{} next to its dependencies", options_.name, options_.version);
        return build(profile, false);
    });
    if (!ran) {
        return forward_error(ran);
    }
    if (!ran->ok) {
        term::warn(
            std::format("`{}` doesn't build in a project that also lists the packages it depends on", options_.name));
        explain(ran->output);
    }
    return ran->ok;
}

/// What a project would list next to the package: the dependencies every build on this platform has.
void Checker::find_dependencies(registry::Index& index) {
    const auto platform = options_.target ? cfg::from_triple(*options_.target) : cfg::host();
    for (const auto& dep : entry_.dependencies) {
        if (dep.optional || dep.build || (dep.platform && !cfg::applies(*dep.platform, platform))) {
            continue;
        }
        listed_.push_back(dep);
        // The program has to be as new as what they need, or cx picks other versions for it.
        if (const auto versions = index.versions(dep.name)) {
            for (const auto& version : **versions) {
                if (version.language.value_or("c++") == entry_.language.value_or("c++")) {
                    listed_standard_ = std::max(listed_standard_, version.public_standard().value_or(0));
                }
            }
        }
    }
}

Result<bool> Checker::run() {
    auto index = open();
    if (!index) {
        return forward_error(index);
    }
    auto versions = options_.registry ? index->versions(options_.name).transform([](const auto* list) { return *list; })
                                      : versions_of(options_.index, options_.name);
    if (!versions) {
        return forward_error(versions);
    }
    const auto entry = std::ranges::find(*versions, options_.version, &IndexVersion::version);
    if (entry == versions->end()) {
        return fail("`{}` {} is not in the index `{}`", options_.name, options_.version,
                    options_.registry.value_or(options_.index.string()));
    }
    entry_ = *entry;
    if (options_.isolated) {
        if (options_.target) {
            return fail_kind(ErrorKind::Usage,
                             "`--isolated` builds for this machine, so it doesn't go with `--target`");
        }
        auto container = open_container(options_.image);
        if (!container) {
            return forward_error(container);
        }
        container_ = std::move(*container);
    }
    const auto platform = check_platform(options_.target);
    term::status("Checking", "{} v{} on {}{}", options_.name, options_.version, platform,
                 container_ ? std::format(" (isolated: {})", container_->label) : "");
    header_ = options_.header ? options_.header : entry_.header;
    auto sources = index->fetch(options_.name, entry_);
    if (!sources) {
        if (options_.registry && sources.error().kind() == ErrorKind::Network) {
            return forward_error(sources); // says nothing about the package
        }
        term::warn(sources.error().message());
        return false;
    }
    sources_ = *sources;
    if (!header_) {
        header_ = registry::find_header(sources_, options_.name).header;
        if (!header_) {
            term::note(
                std::format("cx can't tell which header of `{}` to include, so the check only links it; name one "
                            "with `header` in its entry, or with `--header`",
                            options_.name));
        }
    }
    if (header_ && header_->empty()) {
        header_.reset();
    }
    find_dependencies(*index);
    std::string keys;
    for (const auto& key : options_.keys) {
        keys += (keys.empty() ? "" : ", ") + toml::quote(key);
    }
    // The registry, whose index is signed by `keys`.
    auto ready =
        fs::write_file(project() / ".cx" / "config.toml",
                       std::format("[registries.index-check]\nindex = {}\nkeys = [{}]\n", toml::quote(url_), keys))
            .and_then([&] { return fs::write_file(symbols_file(), ""); })
            .and_then([&] { return fs::create_directories(temp_.dir() / "home"); });
    if (!ready) {
        return forward_error(ready);
    }
    const bool debug = std::ranges::contains(options_.profiles, "debug");
    const auto sets = feature_sets(options_, entry_);
    for (std::size_t i = 0; i < sets.size(); ++i) {
        if (sets.size() > 1) {
            term::status("Checking", "{} v{} with {}", options_.name, options_.version, sets[i].label);
        }
        if (auto written = write({.features = sets[i]}); !written) {
            return forward_error(written);
        }
        for (const auto& profile : options_.profiles) {
            if (!options_.target && !entry_.cx_package) {
                // For CMake's own backend, which doesn't ask for it: the libraries it builds.
                if (auto asked = cmake_external::request(project() / "target" / profile / "build"); !asked) {
                    return forward_error(asked);
                }
            }
            auto built = build(profile, true);
            if (!built) {
                return forward_error(built);
            }
            if (!built->ok) {
                if (const auto use = container_ ? find_network_use(built->output, sources_) : std::nullopt) {
                    term::warn(std::format("`{}` needs the network while CMake configures{}", options_.name,
                                           use->place.empty() ? std::string{}
                                                              : std::format(":\n  {}: {}", use->place, use->command)));
                }
                return false;
            }
        }
        auto linked = link(sets[i], debug || options_.profiles.empty() ? "debug" : options_.profiles.front(), i == 0);
        if (!linked || !*linked) {
            return linked;
        }
    }
    term::status("Passed", "{} v{} on {}", options_.name, options_.version, platform);
    return true;
}

} // namespace

std::string check_platform(const std::optional<std::string>& target) {
    return target.value_or(std::string{provision::host_platform().value_or("unknown")});
}

std::vector<UndefinedSymbol> undefined_symbols(std::string_view output) {
    std::vector<UndefinedSymbol> out;
    std::optional<std::size_t> current; // the symbol whose users the next lines name
    const auto add = [&](std::string_view name, std::string_view user) {
        auto known = std::ranges::find(out, name, &UndefinedSymbol::name);
        if (known == out.end()) {
            known = out.insert(out.end(), {.name = std::string{name}, .users = {}});
        }
        if (auto file = source_name(user); !file.empty() && !std::ranges::contains(known->users, file)) {
            known->users.push_back(std::move(file));
        }
        current = static_cast<std::size_t>(known - out.begin());
    };
    constexpr std::string_view kGnu = "undefined reference to `";
    constexpr std::string_view kLld = "undefined symbol: ";
    constexpr std::string_view kLldUser = ">>> referenced by ";
    constexpr std::string_view kMsvc = "unresolved external symbol ";
    constexpr std::string_view kApple = "\", referenced from:";
    bool apple = false;
    for (const auto part : output | std::views::split('\n')) {
        const auto line = trim(std::string_view{part.begin(), part.end()});
        if (const auto at = line.find(kGnu); at != std::string_view::npos && line.ends_with('\'')) {
            // "/usr/bin/ld: /src/foo.c:12:(.text+0x5): undefined reference to `bar'"
            auto user = trim(line.substr(0, at));
            if (user.ends_with(':')) {
                user.remove_suffix(1);
            }
            if (const auto section = user.rfind(":("); section != std::string_view::npos && user.ends_with(')')) {
                user = user.substr(0, section);
            }
            const auto name = line.substr(at + kGnu.size());
            add(name.substr(0, name.size() - 1), without_line(user));
        } else if (const auto lld = line.find(kLld); lld != std::string_view::npos) {
            add(line.substr(lld + kLld.size()), "");
            apple = false;
        } else if (line.starts_with(kLldUser) && current) {
            // ">>> referenced by foo.c:12 (/src/foo.c:12)"
            const auto user = line.substr(kLldUser.size());
            add(std::string{out[*current].name}, without_line(user.substr(0, user.find(" ("))));
        } else if (const auto msvc = line.find(kMsvc); msvc != std::string_view::npos) {
            // "foo.lib(foo.obj) : error LNK2019: unresolved external symbol bar referenced in function baz"
            auto name = line.substr(msvc + kMsvc.size());
            name = name.substr(0, name.find(" referenced in "));
            add(name, trim(line.substr(0, line.find(" : "))));
        } else if (line.starts_with('"') && line.ends_with(kApple)) {
            add(line.substr(1, line.size() - 1 - kApple.size()), "");
            apple = true;
        } else if (const auto in = line.rfind(" in "); apple && current && in != std::string_view::npos) {
            // "_baz in libfoo.a[3](foo.c.o)"
            add(std::string{out[*current].name}, line.substr(in + 4));
        } else {
            apple = false;
        }
    }
    return out;
}

std::vector<std::string> pulling_symbols(const std::vector<std::vector<ar::Symbol>>& libraries) {
    std::map<std::string_view, std::size_t> definitions;
    for (const auto& library : libraries) {
        for (const auto& symbol : library) {
            ++definitions[symbol.name];
        }
    }
    static constexpr std::array<std::string_view, 5> kMain{"main", "_main", "WinMain", "wmain", "wWinMain"};
    std::vector<std::string> out;
    for (const auto& library : libraries) {
        std::set<std::uint64_t> done;
        for (const auto& symbol : library) {
            if (std::ranges::contains(kMain, symbol.name)) {
                done.insert(symbol.member);
            }
        }
        for (const auto& symbol : library) {
            // What a response file can hold without quotes; compilers use nothing else in names.
            const bool plain = std::ranges::all_of(symbol.name, [](unsigned char c) {
                return c > 0x20 && c < 0x7f && c != '"' && c != '\'' && c != '\\' && c != ',';
            });
            if (plain && !symbol.name.empty() && !symbol.name.starts_with("__gnu_lto") &&
                definitions[symbol.name] == 1 && done.insert(symbol.member).second) {
                out.push_back(symbol.name);
            }
        }
    }
    return out;
}

Result<bool> check(const CheckOptions& options) {
    auto self = process::current_executable();
    auto temp = TempDir::create();
    if (!self || !temp) {
        return std::unexpected(!self ? self.error() : temp.error());
    }
    return Checker{options, std::move(*temp), std::move(*self)}.run();
}

} // namespace cx::index_tools

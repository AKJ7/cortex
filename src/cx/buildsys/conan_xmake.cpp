/**
 * @file conan_xmake.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Dependencies from Conan and xmake.
 *
 * The packages these tools install never enter cx's solver, so `warn_overlaps` compares what their
 * lockfiles list with the resolution afterwards: a library that comes from two sources is linked twice.
 */
#include "cx/buildsys/conan_xmake.hpp"

#include "cx/buildsys/cache.hpp"
#include "cx/buildsys/provision.hpp"
#include "cx/buildsys/toolchain.hpp"
#include "cx/config/config.hpp"
#include "cx/fetch/http.hpp"
#include "cx/formats/json.hpp"
#include "cx/formats/toml.hpp"
#include "cx/project/manifest.hpp"
#include "cx/resolve/resolver.hpp"
#include "cx/support/fs.hpp"
#include "cx/support/process.hpp"
#include "cx/support/term.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <format>
#include <map>
#include <print>
#include <ranges>
#include <set>
#include <string>
#include <vector>

namespace cx::conan_xmake {

namespace {

using std::filesystem::path;

std::optional<std::string> managed_clang_version(const Toolchain& toolchain) {
    if (toolchain.managed && toolchain.managed->family == compilers::Family::Clang) {
        const auto& version = toolchain.managed->version;
        return version.substr(0, version.find('.'));
    }
    return std::nullopt;
}

cfg::Platform platform_of(const Toolchain& toolchain) {
    return toolchain.triple ? cfg::from_triple(*toolchain.triple) : cfg::host();
}

/// `<target>/<tool>/[<triple>-]<profile>/`: the install directory of a back end.
path install_dir(const Context& context, const Toolchain& toolchain, std::string_view tool) {
    return context.target_dir / tool / (toolchain.triple ? *toolchain.triple + "-" + context.profile : context.profile);
}

/// Every option of a package: its declaration's, then those its dependents' features set.
std::vector<std::string> options_of(const ResolvedPackage& pkg) {
    std::vector<std::string> out = pkg.declaration.options;
    for (const auto& option : pkg.feature_options) {
        if (!std::ranges::contains(out, option)) {
            out.push_back(option);
        }
    }
    return out;
}

std::vector<const ResolvedPackage*> packages_of(const Resolution& resolution, ResolvedPackage::Kind kind) {
    std::vector<const ResolvedPackage*> out;
    for (const auto& pkg : resolution.packages) {
        if (pkg.kind == kind) {
            out.push_back(&pkg);
        }
    }
    std::ranges::sort(out, {}, &ResolvedPackage::name);
    return out;
}

std::string names_of(const std::vector<const ResolvedPackage*>& packages) {
    std::string out;
    for (const auto* pkg : packages) {
        out += (out.empty() ? "`" : ", `") + pkg->name + "`";
    }
    return out;
}

/// Runs a tool, hiding its output unless verbose; replays it if the tool fails.
Result<void> run_tool(const std::vector<std::string>& argv, const process::Options& base, std::string_view what) {
    auto options = base;
    if (term::verbose()) {
        options.stdout_to_stderr = true;
        return process::run_checked(argv, options).transform([](const process::Output&) {});
    }
    options.capture_stdout = true;
    return process::run(argv, options).and_then([&](const process::Output& out) -> Result<void> {
        if (!out.ok()) {
            std::print(stderr, "{}", out.stdout_text);
            return fail("{} failed (exit code {}); its output is above", what, out.exit_code);
        }
        return {};
    });
}

/// Whether the stamp records `content` (and `output` exists): the install is done already.
bool stamped(const path& stamp_file, const std::string& content, const path& output) {
    if (!fs::exists(stamp_file) || !fs::exists(output)) {
        return false;
    }
    auto previous = fs::read_file(stamp_file);
    return previous && *previous == content;
}

std::string read_or_empty(const path& file) {
    if (!fs::exists(file)) {
        return "";
    }
    return fs::read_file(file).value_or("");
}

/// CONAN_HOME: the environment's, `<cache>/conan` (so `cx cache` accounts for it), or Conan's own.
std::optional<std::string> conan_home() {
    if (const char* home = std::getenv("CONAN_HOME"); home != nullptr && *home != '\0') {
        return std::string{home};
    }
    if (config::current().conan_user_home()) {
        return std::nullopt;
    }
    auto cache = fs::cache_dir();
    return cache ? std::optional{(*cache / "conan").string()} : std::nullopt;
}

std::string xrepo_name(const ResolvedPackage& pkg) { return pkg.declaration.xmake.name; }

/// The command that runs xrepo: `xmake lua private.xrepo`, which is all the `xrepo` script does.
std::vector<std::string> xrepo_command(const provision::Located& xmake) {
    const auto file = xmake.program.filename().string();
    if (file.starts_with("xrepo")) {
        return {xmake.program.string()};
    }
    return {xmake.program.string(), "lua", "private.xrepo"};
}

/// A name as the overlap check compares it: lower case, `-` as `_`.
std::string comparable(std::string_view name) {
    std::string out;
    for (const char c : name) {
        out += c == '-' ? '_' : static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

/// The names a resolved package goes by: its cx name and its name where it comes from.
std::vector<std::string> aliases_of(const ResolvedPackage& pkg) {
    std::vector<std::string> out{comparable(pkg.name)};
    const auto add = [&](std::string_view name) {
        if (auto key = comparable(name); !key.empty() && !std::ranges::contains(out, key)) {
            out.push_back(std::move(key));
        }
    };
    switch (pkg.kind) {
    case ResolvedPackage::Kind::Conan: add(pkg.declaration.conan.reference.name); break;
    case ResolvedPackage::Kind::Xmake: add(pkg.declaration.xmake.name); break;
    case ResolvedPackage::Kind::Vcpkg: add(pkg.declaration.vcpkg.port); break;
    case ResolvedPackage::Kind::System: add(pkg.declaration.system.package); break;
    default: break;
    }
    return out;
}

/// "`zlib` 1.3.1 from the registry": where a resolved package comes from, for the overlap warning.
std::string described(const ResolvedPackage& pkg) {
    const auto& decl = pkg.declaration;
    switch (pkg.kind) {
    case ResolvedPackage::Kind::System: return std::format("the system package `{}`", decl.system.package);
    case ResolvedPackage::Kind::Vcpkg: return std::format("the vcpkg port `{}`", decl.vcpkg.port);
    case ResolvedPackage::Kind::Conan: return std::format("`{}` from Conan", decl.conan.reference.to_string());
    case ResolvedPackage::Kind::Xmake: return std::format("`{}` from xmake", decl.xmake.to_string());
    default: break;
    }
    const auto version = pkg.version ? " " + pkg.version->to_string() : std::string{};
    switch (decl.kind) {
    case Dependency::Kind::Registry: return std::format("`{}`{} from the registry", pkg.name, version);
    case Dependency::Kind::Git: return std::format("`{}`{} from `{}`", pkg.name, version, decl.git.url);
    case Dependency::Kind::Path:
        return std::format("`{}`{} from the path `{}`", pkg.name, version, decl.path.path.generic_string());
    default: return std::format("`{}`{}", pkg.name, version);
    }
}

} // namespace

Settings conan_settings(const cfg::Platform& platform, const Manifest& root,
                        const std::optional<std::string>& managed_clang, std::string_view build_type) {
    Settings out;
    static const std::map<std::string, std::string, std::less<>> kOs{
        {"linux", "Linux"}, {"macos", "Macos"},     {"windows", "Windows"},       {"android", "Android"},
        {"ios", "iOS"},     {"freebsd", "FreeBSD"}, {"emscripten", "Emscripten"}, {"wasi", "Emscripten"}};
    static const std::map<std::string, std::string, std::less<>> kArch{
        {"x86_64", "x86_64"}, {"aarch64", "armv8"},   {"x86", "x86"},    {"i686", "x86"},
        {"arm", "armv7"},     {"riscv64", "riscv64"}, {"wasm32", "wasm"}};
    if (const auto os = kOs.find(platform.os); os != kOs.end()) {
        out.emplace_back("os", os->second);
    }
    if (const auto arch = kArch.find(platform.arch); arch != kArch.end()) {
        out.emplace_back("arch", arch->second);
    }
    out.emplace_back("build_type", std::string{build_type});
    if (managed_clang) {
        out.emplace_back("compiler", "clang");
        out.emplace_back("compiler.version", *managed_clang);
    }
    if (root.language == Language::Cxx) {
        out.emplace_back("compiler.cppstd", std::to_string(root.standard));
    } else {
        out.emplace_back("compiler.cstd", std::to_string(root.standard));
    }
    return out;
}

std::string conan_option(std::string_view reference_name, std::string_view option) {
    const auto eq = option.find('=');
    if (option.find(':') != std::string_view::npos && option.find(':') < eq) {
        return std::string{option}; // `*:KEY=VALUE` or `other/*:KEY=VALUE`, as written
    }
    return std::format("{}/*:{}", reference_name, option);
}

std::optional<std::string> conanfile(const Resolution& resolution) {
    const auto packages = packages_of(resolution, ResolvedPackage::Kind::Conan);
    if (packages.empty()) {
        return std::nullopt;
    }
    std::vector<std::string> requires_lines;
    std::vector<std::string> options;
    for (const auto* pkg : packages) {
        const auto& reference = pkg->declaration.conan.reference;
        requires_lines.push_back(reference.to_string());
        for (const auto& option : options_of(*pkg)) {
            options.push_back(conan_option(reference.name, option));
        }
    }
    std::ranges::sort(requires_lines);
    std::string out = "# Generated by cx from cx.toml's `conan` dependencies. Do not edit.\n[requires]\n";
    for (const auto& line : requires_lines) {
        out += line + "\n";
    }
    out += "\n[generators]\nCMakeDeps\n\n[options]\n*:shared=False\n";
    for (const auto& line : options) {
        out += line + "\n";
    }
    return out;
}

std::optional<XrepoTarget> xrepo_target(const cfg::Platform& platform, std::string_view build_type) {
    XrepoTarget out;
    out.mode = build_type == "Debug" ? "debug" : "release";
    if (platform.os == "linux") {
        out.plat = "linux";
    } else if (platform.os == "macos") {
        out.plat = "macosx";
    } else if (platform.os == "windows") {
        out.plat = platform.env == "gnu" ? "mingw" : "windows";
    } else if (platform.os == "android") {
        out.plat = "android";
    } else if (platform.os == "ios") {
        out.plat = "iphoneos";
    } else if (platform.os == "freebsd") {
        out.plat = "bsd";
    } else if (platform.arch == "wasm32") {
        out.plat = "wasm";
    } else {
        return std::nullopt;
    }
    if (platform.arch == "x86_64") {
        out.arch = out.plat == "windows" ? "x64" : "x86_64";
    } else if (platform.arch == "aarch64") {
        out.arch = out.plat == "android" ? "arm64-v8a" : "arm64";
    } else if (platform.arch == "x86" || platform.arch == "i686") {
        out.arch = out.plat == "windows" ? "x86" : "i386";
    } else if (platform.arch == "arm") {
        out.arch = out.plat == "android" ? "armeabi-v7a" : "armv7";
    } else if (platform.arch == "wasm32") {
        out.arch = "wasm32";
    } else if (platform.arch == "riscv64") {
        out.arch = "riscv64";
    } else {
        return std::nullopt;
    }
    return out;
}

std::vector<std::string> xrepo_arguments(const XrepoTarget& target, const std::vector<std::string>& configs,
                                         bool managed_clang, const std::string& spec) {
    std::vector<std::string> out{"-p", target.plat, "-a", target.arch, "-m", target.mode, "-k", "static"};
    if (!configs.empty()) {
        std::string joined;
        for (const auto& c : configs) {
            joined += (joined.empty() ? "" : ",") + c;
        }
        out.push_back("--configs=" + joined);
    }
    if (managed_clang) {
        out.emplace_back("--toolchain=clang");
    }
    out.push_back(spec);
    return out;
}

Result<Fetched> parse_fetch(std::string_view json) {
    // xrepo may print notes before the JSON.
    const auto start = json.find('[');
    if (start == std::string_view::npos) {
        return fail("`xrepo fetch --json` printed no JSON array");
    }
    return json::parse(json.substr(start)).and_then([](const json::Value& doc) -> Result<Fetched> {
        const auto* packages = doc.as_array();
        if (packages == nullptr || packages->empty()) {
            return fail("`xrepo fetch --json` reported no package; is it installed?");
        }
        Fetched out;
        const auto append = [](std::vector<std::string>& to, const json::Value* list) {
            const auto* items = list != nullptr ? list->as_array() : nullptr;
            if (items == nullptr) {
                if (list != nullptr && list->as_string() != nullptr) {
                    if (!std::ranges::contains(to, *list->as_string())) {
                        to.push_back(*list->as_string()); // a single value is written as a string
                    }
                }
                return;
            }
            for (const auto& item : *items) {
                if (const auto* text = item.as_string(); text != nullptr && !std::ranges::contains(to, *text)) {
                    to.push_back(*text);
                }
            }
        };
        for (const auto& pkg : *packages) {
            if (pkg.as_object() == nullptr) {
                return fail("`xrepo fetch --json` reported something other than a package");
            }
            if (out.version.empty()) {
                if (const auto* version = pkg.find("version"); version != nullptr && version->as_string() != nullptr) {
                    out.version = *version->as_string();
                }
            }
            append(out.include_dirs, pkg.find("includedirs"));
            append(out.include_dirs, pkg.find("sysincludedirs"));
            append(out.link_dirs, pkg.find("linkdirs"));
            append(out.links, pkg.find("links"));
            append(out.links, pkg.find("syslinks"));
            append(out.defines, pkg.find("defines"));
        }
        return out;
    });
}

std::string imported_target(const std::string& name, const Fetched& fetched) {
    const auto list = [](const std::vector<std::string>& items) {
        std::string out;
        for (const auto& item : items) {
            std::string escaped;
            for (char c : item) {
                if (c == '\\') {
                    escaped += '/';
                } else if (c == '"' || c == '$') {
                    escaped += std::string{"\\"} + c;
                } else {
                    escaped += c;
                }
            }
            out += (out.empty() ? "" : ";") + escaped;
        }
        return "\"" + out + "\"";
    };
    std::string out = std::format("# {} {}\nif(NOT TARGET {}::{})\n  add_library({}::{} INTERFACE IMPORTED)\n", name,
                                  fetched.version, name, name, name, name);
    out += std::format("  set_target_properties({}::{} PROPERTIES\n", name, name);
    out += std::format("    INTERFACE_INCLUDE_DIRECTORIES {}\n", list(fetched.include_dirs));
    out += std::format("    INTERFACE_LINK_DIRECTORIES {}\n", list(fetched.link_dirs));
    out += std::format("    INTERFACE_LINK_LIBRARIES {}\n", list(fetched.links));
    out += std::format("    INTERFACE_COMPILE_DEFINITIONS {})\nendif()\n", list(fetched.defines));
    return out;
}

Result<std::vector<XmakePin>> parse_xmake_lock(std::string_view text) {
    return toml::parse(text, "cx-xmake.lock").and_then([](const toml::Table& doc) -> Result<std::vector<XmakePin>> {
        std::vector<XmakePin> out;
        const auto* packages = toml::find(doc, "package");
        if (packages == nullptr) {
            return out;
        }
        if (!packages->is_array()) {
            return fail("`cx-xmake.lock`: `package` must be an array of tables (`[[package]]`)");
        }
        for (const auto& entry : packages->as_array()) {
            if (!entry.is_table()) {
                return fail("`cx-xmake.lock`: `package` must be an array of tables (`[[package]]`)");
            }
            const auto string = [&](std::string_view key) -> std::optional<std::string> {
                const auto* v = toml::find(entry.as_table(), key);
                return v != nullptr && v->is_string() ? std::optional{v->as_string()} : std::nullopt;
            };
            const auto name = string("name");
            const auto spec = string("spec");
            const auto version = string("version");
            if (!name || !spec || !version) {
                return fail("`cx-xmake.lock`: every `[[package]]` needs `name`, `spec` and `version`; delete the file "
                            "to let cx write it again");
            }
            XmakePin pin{.name = *name, .spec = *spec, .version = *version, .configs = {}};
            if (const auto* configs = toml::find(entry.as_table(), "configs");
                configs != nullptr && configs->is_array()) {
                for (const auto& c : configs->as_array()) {
                    if (c.is_string()) {
                        pin.configs.push_back(c.as_string());
                    }
                }
            }
            out.push_back(std::move(pin));
        }
        return out;
    });
}

std::string write_xmake_lock(std::vector<XmakePin> pins) {
    std::ranges::sort(pins, {}, &XmakePin::name);
    std::string out = "# This file is generated by cx: the versions xrepo resolved for the `xmake` dependencies.\n"
                      "# Commit it with cx.lock; `cx update` changes it.\n";
    for (const auto& pin : pins) {
        out += std::format("\n[[package]]\nname = {}\nspec = {}\nversion = {}\n", toml::quote(pin.name),
                           toml::quote(pin.spec), toml::quote(pin.version));
        if (!pin.configs.empty()) {
            std::string list;
            for (const auto& c : pin.configs) {
                list += (list.empty() ? "" : ", ") + toml::quote(c);
            }
            out += std::format("configs = [{}]\n", list);
        }
    }
    return out;
}

Result<std::vector<std::string>> prepare_conan(const Resolution& resolution, const Toolchain& toolchain,
                                               const Context& context) {
    const auto text = conanfile(resolution);
    if (!text) {
        return std::vector<std::string>{};
    }
    const auto packages = packages_of(resolution, ResolvedPackage::Kind::Conan);
    const auto dir = install_dir(context, toolchain, "conan");
    const auto output = dir / "out";
    const auto lockfile = context.root_dir / "cx-conan.lock";
    if (context.locked && !fs::exists(lockfile)) {
        return fail_kind(ErrorKind::Locked,
                         "`--locked`, but there is no `cx-conan.lock` to install the Conan packages from; build once "
                         "without `--locked` and commit the file");
    }
    const auto home = conan_home();
    // Every build that uses Conan's home keeps it from `cx cache gc`, warm ones included.
    if (auto cache = fs::cache_dir(); cache && home && path{*home} == *cache / "conan") {
        cache::touch(*cache / "conan");
    }
    const auto managed = managed_clang_version(toolchain);
    const auto settings = conan_settings(platform_of(toolchain), resolution.root, managed, context.build_type);
    // The profile Conan's settings start from: `conan.profile`, else one detected for these compilers.
    const auto configured_profile = config::current().conan_profile();
    const auto compilers = std::format("{}\n{}\n{}", toolchain.cc ? toolchain.cc->string() : "",
                                       toolchain.cxx ? toolchain.cxx->string() : "", toolchain.triple.value_or(""));
    const auto profile = configured_profile.value_or("cx-" + fs::hex(fs::fnv1a(compilers)));
    // argv[0] is Conan's program, filled in once it's needed: locating Conan runs `conan --version`, which a
    // warm build must not.
    std::vector<std::string> argv{"", "install", dir.string(), "--output-folder=" + output.string(), "--build=missing"};
    argv.insert(argv.end(), {"-pr:h", profile, "-pr:b", profile});
    for (const auto& [key, value] : settings) {
        argv.insert(argv.end(), {"-s:h", key + "=" + value});
    }
    // Remotes: only when every package can come from the ones named (`conan.remotes`, `remote`).
    std::set<std::string> remotes;
    for (const auto& r : config::current().conan_remotes()) {
        remotes.insert(r);
    }
    const bool all_named =
        !config::current().conan_remotes().empty() ||
        std::ranges::all_of(packages, [](const ResolvedPackage* p) { return p->declaration.conan.remote.has_value(); });
    for (const auto* pkg : packages) {
        if (pkg->declaration.conan.remote) {
            remotes.insert(*pkg->declaration.conan.remote);
        }
    }
    if (all_named) {
        for (const auto& r : remotes) {
            argv.insert(argv.end(), {"-r", r});
        }
    }
    // The stamp: everything but the lockfile arguments (they depend on whether it exists yet), then the lockfile.
    // `tools.conan` stands for the program: a different setting installs again.
    std::string key =
        std::format("{}\n{}\n{}\n", provision::setting(provision::Tool::Conan).value, home.value_or("<user>"), *text);
    for (const auto& a : argv | std::views::drop(1)) {
        key += a + "\n";
    }
    if (context.locked) {
        argv.push_back("--lockfile=" + lockfile.string());
    } else {
        if (fs::exists(lockfile)) {
            argv.insert(argv.end(), {"--lockfile=" + lockfile.string(), "--lockfile-partial"});
        }
        argv.push_back("--lockfile-out=" + lockfile.string());
    }
    const auto stamp = key + read_or_empty(lockfile);
    const auto stamp_file = dir / "cx-conan.stamp";
    const auto prefix_arg = "-DCX_CONAN_PREFIX=" + output.generic_string();
    if (stamped(stamp_file, stamp, output)) {
        return std::vector<std::string>{prefix_arg};
    }
    if (http::offline()) {
        return fail("the Conan packages {} need to be installed (`conan install`), but cx is offline; build once "
                    "without `--offline`",
                    names_of(packages));
    }
    auto conan = provision::require(provision::Tool::Conan);
    if (!conan) {
        return forward_error(conan);
    }
    argv.front() = conan->program.string();
    process::Options options;
    if (home) {
        options.env.emplace_back("CONAN_HOME", *home);
    }
    // Conan's detection finds the same compilers cx builds with.
    if (toolchain.cc) {
        options.env.emplace_back("CC", toolchain.cc->string());
    }
    if (toolchain.cxx) {
        options.env.emplace_back("CXX", toolchain.cxx->string());
    }
    term::status("Installing", "Conan packages {} (`{}`)", names_of(packages), output.string());
    auto prepared = fs::write_if_changed(dir / "conanfile.txt", *text).and_then([&](bool) -> Result<void> {
        if (configured_profile) {
            return {};
        }
        return run_tool({conan->program.string(), "profile", "detect", "--name", profile, "--force"}, options,
                        "`conan profile detect`");
    });
    if (!prepared) {
        return forward_error(prepared);
    }
    // `--lockfile-out` may have changed the lockfile: the stamp records it as it is now.
    return run_tool(argv, options, "`conan install`")
        .and_then([&] { return fs::write_file(stamp_file, key + read_or_empty(lockfile)); })
        .transform([&] { return std::vector<std::string>{prefix_arg}; });
}

Result<std::vector<std::string>> prepare_xmake(const Resolution& resolution, const Toolchain& toolchain,
                                               const Context& context) {
    const auto packages = packages_of(resolution, ResolvedPackage::Kind::Xmake);
    if (packages.empty()) {
        return std::vector<std::string>{};
    }
    const auto target = xrepo_target(platform_of(toolchain), context.build_type);
    if (!target) {
        return fail("xmake has no platform name cx knows for `{}`, so the xmake dependencies {} can't be installed",
                    toolchain.triple.value_or("this platform"), names_of(packages));
    }
    const auto dir = install_dir(context, toolchain, "xmake");
    const auto cmake_file = dir / "cx-xrepo.cmake";
    const auto lockfile = context.root_dir / "cx-xmake.lock";
    std::vector<XmakePin> pins;
    if (fs::exists(lockfile)) {
        auto parsed = fs::read_file(lockfile).and_then([](const std::string& t) { return parse_xmake_lock(t); });
        if (!parsed) {
            return forward_error(parsed);
        }
        pins = std::move(*parsed);
    }
    auto xmake = provision::require(provision::Tool::Xmake);
    if (!xmake) {
        return forward_error(xmake);
    }
    const bool managed = managed_clang_version(toolchain).has_value();
    // What to install: a pinned version where the lockfile has one for the same spec and configs.
    struct Job {
        const ResolvedPackage* pkg;
        std::vector<std::string> configs;
        std::string spec;
        const XmakePin* pin;
    };
    std::vector<Job> jobs;
    std::string stamp =
        std::format("{}\n{} {} {}\n", xmake->program.string(), target->plat, target->arch, target->mode);
    for (const auto* pkg : packages) {
        Job job{.pkg = pkg, .configs = options_of(*pkg), .spec = pkg->declaration.xmake.to_string(), .pin = nullptr};
        std::ranges::sort(job.configs);
        const auto it = std::ranges::find_if(pins, [&](const XmakePin& p) {
            return p.name == pkg->name && p.spec == job.spec && p.configs == job.configs;
        });
        if (it != pins.end()) {
            job.pin = &*it;
        } else if (context.locked) {
            return fail_kind(ErrorKind::Locked,
                             "`--locked`, but `cx-xmake.lock` has no version for `{}` (`{}`); build once without "
                             "`--locked` and commit the file",
                             pkg->name, job.spec);
        }
        const auto installed = job.pin ? xrepo_name(*pkg) + " " + job.pin->version : job.spec;
        for (const auto& a : xrepo_arguments(*target, job.configs, managed, installed)) {
            stamp += a + " ";
        }
        stamp += "\n";
        jobs.push_back(std::move(job));
    }
    stamp += read_or_empty(lockfile);
    const auto stamp_file = dir / "cx-xrepo.stamp";
    const auto cmake_arg = "-DCX_XREPO_CMAKE=" + cmake_file.generic_string();
    if (stamped(stamp_file, stamp, cmake_file)) {
        return std::vector<std::string>{cmake_arg};
    }
    if (http::offline()) {
        return fail("the xmake packages {} need to be installed (`xrepo install`), but cx is offline; build once "
                    "without `--offline`",
                    names_of(packages));
    }
    // xmake refuses to run as root unless told it may (containers, CI).
    const process::Options options{.env = {{"XMAKE_ROOT", "y"}}};
    const auto base = xrepo_command(*xmake);
    std::string cmake = "# Generated by cx from `xrepo fetch --json`. Do not edit.\n";
    std::vector<XmakePin> new_pins;
    term::status("Installing", "xmake packages {} (xrepo)", names_of(packages));
    for (const auto& job : jobs) {
        const auto installed = job.pin ? xrepo_name(*job.pkg) + " " + job.pin->version : job.spec;
        auto install = base;
        install.insert(install.end(), {"install", "-y"});
        const auto args = xrepo_arguments(*target, job.configs, managed, installed);
        install.insert(install.end(), args.begin(), args.end());
        if (auto ran = run_tool(install, options, std::format("`xrepo install {}`", installed)); !ran) {
            return forward_error(ran);
        }
        auto fetch = base;
        fetch.insert(fetch.end(), {"fetch", "--json", "--deps"});
        fetch.insert(fetch.end(), args.begin(), args.end());
        auto fetched = process::run_checked(fetch, {.capture_stdout = true, .env = {{"XMAKE_ROOT", "y"}}})
                           .and_then([](const process::Output& out) { return parse_fetch(out.stdout_text); })
                           .transform_error(
                               cx::context(std::format("could not read what xrepo installed for `{}`", job.pkg->name)));
        if (!fetched) {
            return forward_error(fetched);
        }
        cmake += imported_target(job.pkg->name, *fetched);
        new_pins.push_back(XmakePin{.name = job.pkg->name,
                                    .spec = job.spec,
                                    .version = job.pin ? job.pin->version : fetched->version,
                                    .configs = job.configs});
    }
    const auto lock_text = write_xmake_lock(new_pins);
    if (context.locked && lock_text != read_or_empty(lockfile)) {
        return fail_kind(ErrorKind::Locked,
                         "`--locked`, but `cx-xmake.lock` would change; build without `--locked` to update it");
    }
    return fs::write_if_changed(cmake_file, cmake)
        .and_then([&](bool) { return fs::write_if_changed(lockfile, lock_text); })
        .and_then([&](bool) {
            // The stamp as the next build computes it: with the versions now pinned.
            std::string fresh =
                std::format("{}\n{} {} {}\n", xmake->program.string(), target->plat, target->arch, target->mode);
            for (const auto& pin : new_pins) {
                const auto* pkg = *std::ranges::find(packages, pin.name, &ResolvedPackage::name);
                for (const auto& a :
                     xrepo_arguments(*target, pin.configs, managed, xrepo_name(*pkg) + " " + pin.version)) {
                    fresh += a + " ";
                }
                fresh += "\n";
            }
            return fs::write_file(stamp_file, fresh + lock_text);
        })
        .transform([&] { return std::vector<std::string>{cmake_arg}; });
}

Result<std::vector<Installed>> conan_lock_packages(std::string_view json) {
    return json::parse(json).and_then([](const json::Value& doc) -> Result<std::vector<Installed>> {
        if (doc.as_object() == nullptr) {
            return fail("`cx-conan.lock` is not a Conan 2 lockfile (a JSON object)");
        }
        std::vector<Installed> out;
        const auto* required = doc.find("requires");
        if (required == nullptr) {
            return out;
        }
        const auto* items = required->as_array();
        if (items == nullptr) {
            return fail("`cx-conan.lock`: `requires` must be an array of references");
        }
        for (const auto& item : *items) {
            const auto* text = item.as_string();
            if (text == nullptr) {
                return fail("`cx-conan.lock`: `requires` must be an array of references");
            }
            // `name/version[@user/channel][#revision][%timestamp]`
            auto reference = std::string_view{*text};
            reference = reference.substr(0, reference.find_first_of("#%"));
            reference = reference.substr(0, reference.find('@'));
            const auto slash = reference.find('/');
            if (slash == std::string_view::npos || slash == 0 || slash + 1 == reference.size()) {
                return fail("`cx-conan.lock`: `{}` is not a Conan reference", *text);
            }
            out.push_back({.tool = Tool::Conan,
                           .name = std::string{reference.substr(0, slash)},
                           .version = std::string{reference.substr(slash + 1)}});
        }
        std::ranges::sort(out, {}, &Installed::name);
        return out;
    });
}

std::vector<std::string> overlaps(const Resolution& resolution, const std::vector<Installed>& installed) {
    std::set<std::string> out; // sorted, and one warning per clash however often the lockfile lists it
    for (const auto& item : installed) {
        const bool conan = item.tool == Tool::Conan;
        const auto own = conan ? ResolvedPackage::Kind::Conan : ResolvedPackage::Kind::Xmake;
        const auto key = comparable(item.name);
        for (const auto& pkg : resolution.packages) {
            // Packages from the same tool are one install, which has one copy of each library.
            if (pkg.kind == own || !std::ranges::contains(aliases_of(pkg), key)) {
                continue;
            }
            Dependency replacement;
            replacement.name = pkg.name;
            replacement.kind = conan ? Dependency::Kind::Conan : Dependency::Kind::Xmake;
            replacement.conan.reference = {.name = item.name, .version = item.version};
            replacement.xmake = {.name = item.name, .version = item.version};
            const auto spec =
                conan ? std::format("{}/{}", item.name, item.version) : std::format("{} {}", item.name, item.version);
            // Only the root of a single package overrides, and only with an exact version.
            std::string fix = "keep only one of them";
            if (!pkg.is_external() && !resolution.root.is_workspace_resolution() &&
                exact_external_version(replacement)) {
                fix = std::format("to use {}'s for every package, add `{} = {{ {} = \"{}\" }}` to the root's cx.toml",
                                  conan ? "Conan" : "xmake", pkg.name, conan ? "conan" : "xmake", spec);
            }
            out.insert(std::format("`{}` may be linked twice: {}, and `{}` from {} (in `{}`); two copies of a "
                                   "library in one program can fail to link or misbehave; {}",
                                   pkg.name, described(pkg), spec, conan ? "Conan" : "xmake",
                                   conan ? "cx-conan.lock" : "cx-xmake.lock", fix));
        }
    }
    return {out.begin(), out.end()};
}

void warn_overlaps(const Resolution& resolution, const Context& context) {
    const auto uses = [&](ResolvedPackage::Kind kind) {
        return std::ranges::any_of(resolution.packages, [&](const ResolvedPackage& p) { return p.kind == kind; });
    };
    std::vector<Installed> installed;
    // A lockfile without packages of its kind is left over from earlier builds: nothing of it is installed.
    if (const auto lockfile = context.root_dir / "cx-conan.lock";
        uses(ResolvedPackage::Kind::Conan) && fs::exists(lockfile)) {
        auto packages = fs::read_file(lockfile).and_then([](const std::string& t) { return conan_lock_packages(t); });
        if (packages) {
            installed.insert(installed.end(), packages->begin(), packages->end());
        }
    }
    if (const auto lockfile = context.root_dir / "cx-xmake.lock";
        uses(ResolvedPackage::Kind::Xmake) && fs::exists(lockfile)) {
        auto pins = fs::read_file(lockfile).and_then([](const std::string& t) { return parse_xmake_lock(t); });
        // Pins are by cx name; xrepo knows the package by the spec's.
        for (const auto& pin : pins ? *pins : std::vector<XmakePin>{}) {
            const auto* pkg = resolution.find(pin.name);
            if (pkg != nullptr && pkg->kind == ResolvedPackage::Kind::Xmake) {
                // xrepo reports versions as `v0.8.3`; specs take `0.8.3`.
                auto version = pin.version;
                if (version.size() > 1 && version[0] == 'v' && std::isdigit(static_cast<unsigned char>(version[1]))) {
                    version.erase(0, 1);
                }
                installed.push_back({.tool = Tool::Xmake, .name = xrepo_name(*pkg), .version = std::move(version)});
            }
        }
    }
    for (const auto& warning : overlaps(resolution, installed)) {
        term::warn(warning);
    }
}

Result<void> forget_pins(const path& root_dir, const Resolution& resolution, const std::vector<std::string>& names) {
    const auto conan_lock = root_dir / "cx-conan.lock";
    const auto xmake_lock = root_dir / "cx-xmake.lock";
    if (names.empty()) {
        return fs::remove_file(conan_lock).and_then([&] { return fs::remove_file(xmake_lock); });
    }
    if (fs::exists(xmake_lock)) {
        auto pins = fs::read_file(xmake_lock).and_then([](const std::string& t) { return parse_xmake_lock(t); });
        if (!pins) {
            return forward_error(pins);
        }
        std::erase_if(*pins, [&](const XmakePin& p) { return std::ranges::contains(names, p.name); });
        if (auto written = fs::write_if_changed(xmake_lock, write_xmake_lock(*pins)); !written) {
            return forward_error(written);
        }
    }
    if (!fs::exists(conan_lock)) {
        return {};
    }
    std::vector<std::string> requires_args;
    for (const auto& name : names) {
        if (const auto* pkg = resolution.find(name); pkg != nullptr && pkg->kind == ResolvedPackage::Kind::Conan) {
            requires_args.push_back("--requires=" + pkg->declaration.conan.reference.name + "/*");
        }
    }
    if (requires_args.empty()) {
        return {};
    }
    auto conan = provision::require(provision::Tool::Conan);
    if (!conan) {
        return forward_error(conan);
    }
    std::vector<std::string> argv{conan->program.string(), "lock", "remove", "--lockfile=" + conan_lock.string(),
                                  "--lockfile-out=" + conan_lock.string()};
    argv.insert(argv.end(), requires_args.begin(), requires_args.end());
    process::Options options;
    if (const auto home = conan_home()) {
        options.env.emplace_back("CONAN_HOME", *home);
    }
    return run_tool(argv, options, "`conan lock remove`");
}

} // namespace cx::conan_xmake

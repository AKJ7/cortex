/**
 * @file ninja_gen.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief The Ninja backend: compile and link commands for GCC and Clang, modules, tests and install lists.
 *
 * The commands follow what the generated CMake makes CMake write, so the two backends build
 * the same objects: `<defines> <includes> <flags>`, the build type's flags (`-g`, or
 * `-O3 -DNDEBUG`), `-std=c++<N>` (C: `-std=gnu<N>`, as CMake's default extensions), `-fPIC`
 * for libraries, the profile's settings for the members, and include directories of
 * dependencies as `-isystem`.
 */
#include "cx/buildsys/ninja_gen.hpp"

#include "cx/buildsys/build_model.hpp"
#include "cx/buildsys/cmake_gen.hpp"
#include "cx/buildsys/lints.hpp"
#include "cx/formats/json.hpp"
#include "cx/support/fs.hpp"

#include <algorithm>
#include <cctype>
#include <format>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace cx::ninja_gen {
namespace {

using std::filesystem::path;

std::string upper(std::string_view s) {
    std::string out{s};
    std::ranges::transform(out, out.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    return out;
}

/// A value in a Ninja variable: `$` is Ninja's escape character.
std::string escape_value(std::string_view text) {
    std::string out;
    for (char c : text) {
        out += c == '$' ? std::string{"$$"} : std::string(1, c);
    }
    return out;
}

/// A path in a `build` line, where spaces and colons separate paths.
std::string ninja_path(const path& p) {
    std::string out;
    for (char c : p.generic_string()) {
        if (c == '$' || c == ' ' || c == ':') {
            out += '$';
        }
        out += c;
    }
    return out;
}

std::string paths(const std::vector<path>& items) {
    std::string out;
    for (const auto& p : items) {
        out += " " + ninja_path(p);
    }
    return out;
}

/// A command's words for the shell, as one Ninja value.
std::string command_value(const std::vector<std::string>& words) {
    std::string out;
    for (const auto& w : words) {
        out += (out.empty() ? "" : " ") + shell_quote(w);
    }
    return escape_value(out);
}

/// A CMake bracket argument, for CTestTestfile.cmake.
std::string bracket(std::string_view text) {
    std::string equals = "=";
    while ((std::string{text} + "]").find("]" + equals + "]") != std::string::npos) {
        equals += '=';
    }
    return std::format("[{0}[{1}]{0}]", equals, text);
}

bool is_c_source(const path& file) { return file.extension() == ".c"; }

/// Whether cx runs on Windows (a function, so the check isn't a constant condition).
bool windows_host() {
#ifdef _WIN32
    return true;
#else
    return false;
#endif
}

void add_unique(std::vector<std::string>& list, const std::string& item) {
    if (!std::ranges::contains(list, item)) {
        list.push_back(item);
    }
}

/// What users of a package's library get when they compile.
struct Interface {
    /** Include directories, and whether each is a system directory. */
    std::vector<std::pair<path, bool>> includes;
    std::vector<std::string> defines;
    std::map<Language, int> standards;
    bool import_std = false;

    void merge(const Interface& other) {
        for (const auto& inc : other.includes) {
            add_include(inc.first, inc.second);
        }
        for (const auto& d : other.defines) {
            add_unique(defines, d);
        }
        for (const auto& [language, standard] : other.standards) {
            auto& mine = standards[language];
            mine = std::max(mine, standard);
        }
        import_std = import_std || other.import_std;
    }

    void add_include(const path& dir, bool system) {
        if (!std::ranges::contains(includes, dir, &std::pair<path, bool>::first)) {
            includes.emplace_back(dir, system);
        }
    }
};

/// One package the backend builds: its manifest, layout, dependencies and library files.
struct Package {
    std::string name;
    std::reference_wrapper<const Manifest> manifest;
    std::reference_wrapper<const PackageLayout> layout;
    std::vector<std::string> deps;
    std::vector<std::string> dev_deps;
    std::vector<std::string> features;
    bool member = false;
    std::set<std::string> public_deps = {};
    Interface iface = {};
    std::optional<path> static_lib = std::nullopt;
    std::optional<path> shared_lib = std::nullopt;
    /** Position in dependency order: dependencies come first. */
    std::size_t order = 0;

    [[nodiscard]] const Manifest& m() const { return manifest.get(); }
    [[nodiscard]] const PackageLayout& l() const { return layout.get(); }
};

/// A module some source provides, and the file importers read.
struct Provider {
    path bmi;
    std::string package;
    path source;
    std::vector<std::string> imports;
};

enum class Kind { Static, Shared, Executable };

/// Tokens of C++ text that module declarations are made of.
class ModuleScanner {
public:
    explicit ModuleScanner(std::string_view text) : text_(text) {}

    ModuleInfo run() {
        ModuleInfo out;
        bool at_start = true;
        std::string current; // the module this unit belongs to, for `import :part;`
        while (true) {
            auto token = next();
            if (token.empty()) {
                break;
            }
            if (!at_start) {
                at_start = token == ";" || token == "{" || token == "}";
                continue;
            }
            bool exported = false;
            if (token == "export") {
                exported = true;
                token = next();
            }
            if (token == "module") {
                auto name = next();
                if (name == ";" || name == ":") { // `module;` or `module :private;`
                    at_start = name == ";";
                    continue;
                }
                auto full = dotted(name);
                std::string partition;
                auto after = next();
                if (after == ":") {
                    partition = dotted(next());
                    after = next();
                }
                if (after == ";" && !full.empty()) {
                    current = full;
                    if (exported || !partition.empty()) {
                        out.provides = partition.empty() ? full : full + ":" + partition;
                        out.interface = exported;
                    } else {
                        out.imports.push_back(full); // an implementation unit imports its interface
                    }
                }
                at_start = after == ";" || after == "{" || after == "}";
                continue;
            }
            if (token == "import") {
                auto name = next();
                if (name == "<") {
                    std::string header;
                    for (auto t = next(); !t.empty() && t != ">"; t = next()) {
                        header += t;
                    }
                    out.header_units.push_back("<" + header + ">");
                } else if (name.starts_with('"')) {
                    out.header_units.push_back(name);
                } else if (name == ":") {
                    out.imports.push_back(current + ":" + dotted(next()));
                } else if (!name.empty() && is_identifier(name.front())) {
                    out.imports.push_back(dotted(name));
                }
                at_start = false;
                for (auto t = next(); !t.empty(); t = next()) {
                    if (t == ";") {
                        at_start = true;
                        break;
                    }
                }
                continue;
            }
            at_start = token == ";" || token == "{" || token == "}";
        }
        return out;
    }

private:
    std::string_view text_;
    std::size_t pos_ = 0;
    bool line_start_ = true;

    static bool is_identifier(char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_'; }

    /// `a` followed by `.b.c` tokens: one dotted module name.
    std::string dotted(std::string name) {
        while (pos_ < text_.size() && text_[pos_] == '.') {
            ++pos_;
            name += "." + next();
        }
        return name;
    }

    void skip_space_and_comments() {
        while (pos_ < text_.size()) {
            const char c = text_[pos_];
            if (c == '\n') {
                line_start_ = true;
                ++pos_;
            } else if (c == ' ' || c == '\t' || c == '\r' || c == '\f' || c == '\v') {
                ++pos_;
            } else if (text_.substr(pos_, 2) == "//") {
                pos_ = std::min(text_.find('\n', pos_), text_.size());
            } else if (text_.substr(pos_, 2) == "/*") {
                const auto end = text_.find("*/", pos_ + 2);
                pos_ = end == std::string_view::npos ? text_.size() : end + 2;
            } else if (c == '#' && line_start_) {
                // A preprocessor line, with its continuations.
                while (pos_ < text_.size() && text_[pos_] != '\n') {
                    if (text_[pos_] == '\\' && pos_ + 1 < text_.size() && text_[pos_ + 1] == '\n') {
                        ++pos_;
                    }
                    ++pos_;
                }
            } else {
                return;
            }
        }
    }

    void skip_quoted(char quote) {
        ++pos_;
        while (pos_ < text_.size() && text_[pos_] != quote && text_[pos_] != '\n') {
            pos_ += text_[pos_] == '\\' ? 2 : 1;
        }
        ++pos_;
    }

    /// The next token: an identifier, a string literal (as written), or one character; "" at the end.
    std::string next() {
        skip_space_and_comments();
        line_start_ = false;
        if (pos_ >= text_.size()) {
            return {};
        }
        const auto start = pos_;
        const char c = text_[pos_];
        if (is_identifier(c)) {
            while (pos_ < text_.size() && is_identifier(text_[pos_])) {
                ++pos_;
            }
            const auto word = text_.substr(start, pos_ - start);
            // A raw string: R"delim( ... )delim", also LR, uR, UR and u8R.
            if (pos_ < text_.size() && text_[pos_] == '"' && word.ends_with('R') &&
                (word == "R" || word == "LR" || word == "uR" || word == "UR" || word == "u8R")) {
                const auto open = text_.find('(', pos_);
                if (open != std::string_view::npos) {
                    const auto delim = std::string{")"} + std::string{text_.substr(pos_ + 1, open - pos_ - 1)} + "\"";
                    const auto end = text_.find(delim, open);
                    pos_ = end == std::string_view::npos ? text_.size() : end + delim.size();
                    return "\"raw\"";
                }
            }
            if (pos_ < text_.size() && (text_[pos_] == '"' || text_[pos_] == '\'') &&
                (word == "L" || word == "u" || word == "U" || word == "u8")) {
                skip_quoted(text_[pos_]);
                return "\"string\"";
            }
            return std::string{word};
        }
        if (c == '"' || c == '\'') {
            skip_quoted(c);
            return std::string{text_.substr(start, std::min(pos_, text_.size()) - start)};
        }
        ++pos_;
        return std::string(1, c);
    }
};

class Writer {
public:
    Writer(const Resolution& resolution, const std::map<std::string, PackageLayout>& layouts, const Settings& settings)
        : res_(resolution), layouts_(layouts), s_(settings),
          members_(resolution.root.is_workspace_resolution() ? resolution.root.workspace_members
                                                             : std::vector<std::string>{resolution.root.name}) {}

    Result<Output> run() {
        if (auto collected = collect(); !collected) {
            return forward_error(collected);
        }
        if (auto scanned = scan(); !scanned) {
            return forward_error(scanned);
        }
        rules();
        for (auto& pkg : packages_) {
            if (auto emitted = emit_package(pkg); !emitted) {
                return forward_error(emitted);
            }
        }
        for (auto& pkg : packages_) {
            if (!pkg.member) {
                continue;
            }
            for (const auto& t : pkg.l().targets) {
                if (auto emitted = emit_executable(pkg, t); !emitted) {
                    return forward_error(emitted);
                }
            }
        }
        finish();
        return std::move(output_);
    }

private:
    const Resolution& res_;
    const std::map<std::string, PackageLayout>& layouts_;
    const Settings& s_;
    std::vector<std::string> members_;
    std::vector<Package> packages_;
    std::map<std::string, Provider> providers_;
    std::map<path, ModuleInfo> scans_;
    std::string out_;
    json::Array commands_;
    std::string ctest_;
    std::string install_;
    Output output_;
    std::vector<path> defaults_;
    std::map<std::string, std::vector<path>> groups_;
    std::vector<path> bmis_;

    [[nodiscard]] bool is_member(std::string_view name) const { return std::ranges::contains(members_, name); }
    [[nodiscard]] bool clang() const {
        return s_.cxx.kind == std_module::Kind::Clang || s_.cxx.kind == std_module::Kind::AppleClang;
    }
    [[nodiscard]] bool gcc() const { return s_.cxx.kind == std_module::Kind::Gcc; }

    [[nodiscard]] std::optional<std::reference_wrapper<const Package>> find(std::string_view name) const {
        const auto it = std::ranges::find(packages_, name, &Package::name);
        return it == packages_.end() ? std::nullopt : std::optional{std::cref(*it)};
    }

    template <typename... Args>
    void line(std::format_string<Args...> fmt, Args&&... args) {
        out_ += std::format(fmt, std::forward<Args>(args)...);
        out_ += '\n';
    }

    Result<void> collect() {
        const auto layout = [&](const std::string& name) -> Result<std::reference_wrapper<const PackageLayout>> {
            const auto it = layouts_.find(name);
            if (it == layouts_.end()) {
                return fail("internal error: no layout for `{}`", name);
            }
            return std::cref(it->second);
        };
        std::size_t order = 0;
        for (const auto& pkg : res_.packages) {
            if (pkg.kind != ResolvedPackage::Kind::Native || !pkg.manifest) {
                return fail("internal error: the Ninja backend can't build `{}`", pkg.name);
            }
            auto l = layout(pkg.name);
            if (!l) {
                return forward_error(l);
            }
            std::vector<std::string> dev;
            if (is_member(pkg.name)) {
                for (const auto& d : pkg.manifest->dev_dependencies) {
                    if (res_.find(d.name) != nullptr) {
                        dev.push_back(d.name);
                    }
                }
            }
            packages_.push_back(Package{.name = pkg.name,
                                        .manifest = std::cref(*pkg.manifest),
                                        .layout = *l,
                                        .deps = pkg.dependencies,
                                        .dev_deps = std::move(dev),
                                        .features = pkg.features,
                                        .member = is_member(pkg.name),
                                        .order = order++});
        }
        if (!res_.root.is_workspace_resolution()) {
            auto l = layout(res_.root.name);
            if (!l) {
                return forward_error(l);
            }
            packages_.push_back(Package{.name = res_.root.name,
                                        .manifest = std::cref(res_.root),
                                        .layout = *l,
                                        .deps = res_.root_dependencies,
                                        .dev_deps = res_.root_dev_dependencies,
                                        .features = res_.root_features,
                                        .member = true,
                                        .order = order++});
        }
        for (auto& pkg : packages_) {
            const auto& m = pkg.m();
            const auto& l = pkg.l();
            if (!pkg.member && !l.has_library()) {
                return fail("dependency `{}` is not a library: it has no `include/` directory and no library "
                            "sources in `src/`",
                            pkg.name);
            }
            if (!l.module_units.empty() && (m.language != Language::Cxx || m.standard < 20)) {
                return fail("package `{}` has C++20 module units (`{}`), but its `package.standard` is {}; set it "
                            "to 20 or newer",
                            pkg.name, l.module_units.front().filename().string(), m.standard);
            }
            if (m.import_std && (m.language != Language::Cxx || m.standard < 23)) {
                return fail("package `{}` sets `import-std = true`, which needs `package.standard = 23` or newer",
                            pkg.name);
            }
            const auto kind = pkg.member ? m.library_kind : LibraryKind::Static;
            if (!l.compiles_library() && kind != LibraryKind::Static) {
                return fail("package `{}` sets `lib.kind = \"{}\"`, but its library has no sources in `src/` (a "
                            "header-only library is never compiled)",
                            pkg.name, to_string(kind));
            }
            auto public_deps = build_model::public_dependencies(res_, m, l, pkg.deps, pkg.member);
            if (!public_deps) {
                return forward_error(public_deps);
            }
            pkg.public_deps = std::move(*public_deps);
        }
        // Interfaces in dependency order: a package's dependencies are done before it.
        for (auto& pkg : packages_) {
            pkg.iface = own_interface(pkg, false);
            for (const auto& dep : pkg.deps) {
                const auto d = find(dep);
                if (!d) {
                    return fail("internal error: unresolved dependency `{}`", dep);
                }
                // A header-only library passes everything on; a compiled one its public dependencies.
                if (!pkg.l().compiles_library() || pkg.public_deps.contains(dep)) {
                    pkg.iface.merge(d->get().iface);
                }
            }
        }
        return {};
    }

    [[nodiscard]] path export_dir(const Package& pkg) const {
        return s_.build_dir / "cx_export" / to_identifier(pkg.name);
    }

    /// What a package's library gives its users itself, before its dependencies.
    /// `shared`: the shared library of `kind = "both"`, without `<ID>_STATIC_DEFINE`.
    [[nodiscard]] Interface own_interface(const Package& pkg, bool shared) const {
        Interface out;
        const auto& m = pkg.m();
        const auto& l = pkg.l();
        if (l.has_include_dir) {
            out.add_include(m.root / "include", !pkg.member);
        }
        if (l.compiles_library()) {
            out.add_include(export_dir(pkg), !pkg.member);
            const auto kind = pkg.member ? m.library_kind : LibraryKind::Static;
            if (kind != LibraryKind::Shared && !shared) {
                out.defines.push_back(upper(to_identifier(pkg.name)) + "_STATIC_DEFINE");
            }
        }
        for (const auto& d : m.build.include_dirs) {
            out.add_include(m.root / d, false);
        }
        for (const auto& f : pkg.features) {
            out.defines.push_back(feature_macro(pkg.name, f) + "=1");
        }
        out.standards[m.language] = m.standard;
        out.import_std = m.import_std;
        return out;
    }

    /// Every source that may import modules, and the modules each package provides.
    Result<void> scan() {
        const bool any = std::ranges::any_of(
            packages_, [](const Package& p) { return !p.l().module_units.empty() || p.m().import_std; });
        if (!any) {
            return {};
        }
        const auto read = [&](const Package& pkg, const path& file) -> Result<void> {
            if (is_c_source(file) || scans_.contains(file)) {
                return {};
            }
            auto text = fs::read_file(file);
            if (!text) {
                return forward_error(text);
            }
            auto info = scan_modules(*text);
            if (!info.header_units.empty()) {
                return fail("`{}` imports the header unit `{}`; cx builds named modules only (`import name;`), so "
                            "`#include` it instead",
                            file.string(), info.header_units.front());
            }
            if (info.provides) {
                const auto bmi_name = [&] {
                    auto name = *info.provides;
                    std::ranges::replace(name, ':', '-');
                    return name + (gcc() ? ".gcm" : ".pcm");
                }();
                const auto [it, inserted] =
                    providers_.try_emplace(*info.provides, Provider{.bmi = s_.build_dir / "modules" / bmi_name,
                                                                    .package = pkg.name,
                                                                    .source = file,
                                                                    .imports = info.imports});
                if (!inserted) {
                    return fail("both `{}` and `{}` provide the module `{}`", it->second.source.string(), file.string(),
                                *info.provides);
                }
            }
            scans_.emplace(file, std::move(info));
            return {};
        };
        for (const auto& pkg : packages_) {
            for (const auto& src : pkg.l().library_sources) {
                if (auto r = read(pkg, src); !r) {
                    return r;
                }
            }
            for (const auto& unit : pkg.l().module_units) {
                if (auto r = read(pkg, unit); !r) {
                    return r;
                }
            }
            if (pkg.member) {
                for (const auto& t : pkg.l().targets) {
                    for (const auto& src : t.sources) {
                        if (auto r = read(pkg, src); !r) {
                            return r;
                        }
                    }
                }
            }
        }
        if (s_.std_module) {
            for (const auto& [name, bmi] : s_.std_module->bmis) {
                providers_.try_emplace(name, Provider{.bmi = bmi, .package = "", .source = {}, .imports = {}});
            }
            providers_["std.compat"].imports = {"std"};
        }
        for (const auto& [name, provider] : providers_) {
            bmis_.push_back(provider.bmi);
        }
        if (gcc()) {
            std::vector<std::pair<std::string, path>> map;
            for (const auto& [name, provider] : providers_) {
                map.emplace_back(name, provider.bmi);
            }
            output_.files.emplace_back(s_.build_dir / "cx-modules.map", std_module::gcc_mapper(map));
        }
        return {};
    }

    /// The modules a source imports, directly and through the modules it imports.
    Result<std::vector<std::string>> import_closure(const Package& pkg, const path& source) const {
        std::vector<std::string> out;
        const auto it = scans_.find(source);
        if (it == scans_.end()) {
            return out;
        }
        std::vector<std::string> todo = it->second.imports;
        while (!todo.empty()) {
            const auto name = todo.back();
            todo.pop_back();
            if (std::ranges::contains(out, name)) {
                continue;
            }
            const auto provider = providers_.find(name);
            if (provider == providers_.end()) {
                if (name == "std" || name == "std.compat") {
                    return fail("`{}` imports `{}`, but `{}` doesn't set `import-std = true`; add it to `[package]` "
                                "in `{}`",
                                source.string(), name, pkg.name, pkg.m().manifest_path().string());
                }
                return fail("`{}` imports the module `{}`, which no package of the build provides", source.string(),
                            name);
            }
            out.push_back(name);
            todo.insert(todo.end(), provider->second.imports.begin(), provider->second.imports.end());
        }
        std::ranges::sort(out);
        return out;
    }

    void rules() {
        line("# Generated by cx from {}. Do not edit: changes are overwritten on every build.",
             res_.root.manifest_path().generic_string());
        line("ninja_required_version = 1.10");
        line("");
        line("cxx = {}", command_value({s_.cxx.program.string()}));
        if (s_.cc) {
            line("cc = {}", command_value({s_.cc->program.string()}));
        }
        line("ar = {}", command_value({s_.ar.string()}));
        line("launcher = {}", s_.launcher.empty() ? std::string{} : command_value({s_.launcher}));
        line("");
        for (const auto& [rule, compiler, what] : {std::tuple{"cc", "cc", "C"}, std::tuple{"cxx", "cxx", "CXX"}}) {
            if (std::string_view{compiler} == "cc" && !s_.cc) {
                continue;
            }
            line("rule {}", rule);
            line("  command = $launcher ${} $flags -MD -MT $out -MF $out.d -o $out -c $in", compiler);
            line("  depfile = $out.d");
            line("  deps = gcc");
            line("  description = Building {} object $out", what);
            line("");
        }
        // Module interface units: the object and the BMI importers read.
        line("rule cxx_module");
        if (gcc()) {
            line("  command = $cxx $flags -MD -MT $out -MF $out.d -x c++ -o $out -c $in");
        } else {
            line("  command = $cxx $flags -MD -MT $out -MF $out.d -x c++-module -fmodule-output=$bmi -o $out -c $in");
        }
        line("  depfile = $out.d");
        line("  deps = gcc");
        line("  description = Building CXX object $out");
        line("");
        line("rule archive");
        line("  command = rm -f $out && $ar $arflags $out $in");
        line("  description = Linking CXX static library $out");
        line("");
        line("rule link");
        line("  command = $linker $ldflags $in -o $out $libs");
        line("  description = Linking $what $out");
        line("");
    }

    /// The build type's flags, which CMake also passes when linking.
    [[nodiscard]] std::vector<std::string> build_type_flags() const {
        if (s_.profile.cmake_build_type() == "Release") {
            return {"-O3", "-DNDEBUG"};
        }
        return {"-g"};
    }

    /// Flags every compile of every package gets: sanitizers, LTO, reproducible paths, colors.
    /// CMake's `-arch` on Apple Silicon (Settings::apple_arch), for compiling and linking.
    [[nodiscard]] std::vector<std::string> arch_flags() const {
        if (s_.apple_arch.empty() || !clang()) {
            return {};
        }
        return {"-arch", s_.apple_arch};
    }

    [[nodiscard]] std::vector<std::string> global_compile_flags() const {
        std::vector<std::string> out = arch_flags();
        out.emplace_back(clang() ? (s_.color ? "-fcolor-diagnostics" : "-fno-color-diagnostics")
                                 : (s_.color ? "-fdiagnostics-color=always" : "-fno-diagnostics-color"));
        const auto& p = s_.profile;
        if (!p.sanitizers.empty()) {
            std::string list;
            for (const auto& name : p.sanitizers) {
                list += (list.empty() ? "" : ",") + name;
            }
            out.push_back("-fsanitize=" + list);
            out.emplace_back("-fno-omit-frame-pointer");
        }
        if (p.lto) {
            if (gcc()) {
                out.insert(out.end(), {"-flto=auto", "-fno-fat-lto-objects"});
            } else {
                out.emplace_back("-flto=thin");
            }
        }
        if (p.reproducible) {
            for (const auto& map : s_.prefix_maps) {
                out.push_back("-ffile-prefix-map=" + map);
            }
        }
        if (s_.sysroot) {
            out.push_back("--sysroot=" + s_.sysroot->generic_string());
        }
        return out;
    }

    /// Flags every link gets: the build type's, sanitizers, LTO, the build id, static linking.
    [[nodiscard]] std::vector<std::string> global_link_flags(bool executable) const {
        auto out = build_type_flags();
        const auto arch = arch_flags();
        out.insert(out.end(), arch.begin(), arch.end());
        const auto& p = s_.profile;
        if (!p.sanitizers.empty()) {
            std::string list;
            for (const auto& name : p.sanitizers) {
                list += (list.empty() ? "" : ",") + name;
            }
            out.push_back("-fsanitize=" + list);
            out.emplace_back("-fno-omit-frame-pointer");
        }
        if (p.lto) {
            out.emplace_back(gcc() ? "-flto=auto" : "-flto=thin");
        }
        if (p.reproducible && !s_.apple) {
            out.emplace_back("-Wl,--build-id=sha1");
        }
        if (s_.sysroot) {
            out.push_back("--sysroot=" + s_.sysroot->generic_string());
        }
        if (executable && s_.static_link) {
            out.emplace_back("-static");
        }
        return out;
    }

    /// The root's (members') profile settings: opt-level, debug info, defines and flags.
    void member_flags(std::vector<std::string>& flags, std::vector<std::string>& defines) const {
        const auto& p = s_.profile;
        if (p.overrides_opt_level()) {
            flags.push_back("-O" + p.opt_level);
        }
        if (p.overrides_debug()) {
            flags.emplace_back(p.debug ? "-g" : "-g0");
        }
        for (const auto& d : p.defines) {
            defines.push_back(d);
        }
        flags.insert(flags.end(), p.flags.begin(), p.flags.end());
        if (p.reproducible) {
            flags.emplace_back("-Wdate-time");
        }
        if (s_.time_trace && clang()) {
            flags.emplace_back("-ftime-trace");
        }
    }

    /// cmake_gen's emit_lints() for this backend's compilers: the default set for any compiler,
    /// anything else for GCC and Clang only; CMake's COMPILE_WARNING_AS_ERROR is `-Werror`.
    [[nodiscard]] std::map<Language, std::vector<std::string>> lint_flags(const LintsSpec& spec) const {
        std::map<Language, std::vector<std::string>> out;
        for (const auto language : {Language::C, Language::Cxx}) {
            const auto kind = language == Language::C && s_.cc ? s_.cc->kind : s_.cxx.kind;
            const auto compiler = kind == std_module::Kind::Gcc ? std::optional{lints::Compiler::Gcc}
                                  : kind == std_module::Kind::Clang || kind == std_module::Kind::AppleClang
                                      ? std::optional{lints::Compiler::Clang}
                                      : std::nullopt;
            auto& flags = out[language];
            if (lints::is_default_set(spec)) {
                flags = {"-Wall", "-Wextra", "-Wpedantic"};
            } else if (compiler) {
                flags = lints::flags(spec, *compiler, language == Language::Cxx);
            }
            if (spec.deny_warnings || s_.deny_warnings) {
                flags.emplace_back("-Werror");
            }
        }
        return out;
    }

    static std::string standard_flag(Language language, int standard) {
        return language == Language::Cxx ? std::format("-std=c++{}", standard) : std::format("-std=gnu{}", standard);
    }

    /// The compile settings of one target: CMake's `<DEFINES> <INCLUDES> <FLAGS>`, per language.
    struct Compile {
        std::vector<std::string> defines;
        std::vector<std::pair<path, bool>> includes;
        std::vector<std::string> flags;
        std::map<Language, int> standards;
        bool import_std = false;
        std::string id; // the target, for object paths
        /** The warnings for each language, where `flags` has the "\x01lints" marker. */
        std::map<Language, std::vector<std::string>> lints = {};

        [[nodiscard]] std::vector<std::string> words(Language language) const {
            std::vector<std::string> out;
            for (const auto& d : defines) {
                out.push_back("-D" + d);
            }
            for (const auto& [dir, system] : includes) {
                if (system) {
                    out.insert(out.end(), {"-isystem", dir.generic_string()});
                } else {
                    out.push_back("-I" + dir.generic_string());
                }
            }
            const auto append = [&](auto first, auto last) {
                for (auto it = first; it != last; ++it) {
                    if (*it != "\x01lints") {
                        out.push_back(*it);
                    } else if (const auto l = lints.find(language); l != lints.end()) {
                        out.insert(out.end(), l->second.begin(), l->second.end());
                    }
                }
            };
            const auto split = std::ranges::find(flags, std::string{"\x01std"});
            append(flags.begin(), split);
            if (const auto it = standards.find(language); it != standards.end()) {
                out.push_back(standard_flag(language, it->second));
            }
            if (split != flags.end()) {
                append(std::next(split), flags.end());
            }
            return out;
        }
    };

    /// Adds the interfaces of the named dependencies (their includes, defines, standards).
    void use(Compile& c, const std::vector<std::string>& deps) {
        for (const auto& dep : deps) {
            if (const auto d = find(dep)) {
                const auto& i = d->get().iface;
                for (const auto& inc : i.includes) {
                    if (!std::ranges::contains(c.includes, inc.first, &std::pair<path, bool>::first)) {
                        c.includes.push_back(inc);
                    }
                }
                for (const auto& def : i.defines) {
                    add_unique(c.defines, def);
                }
                for (const auto& [language, standard] : i.standards) {
                    auto& mine = c.standards[language];
                    mine = std::max(mine, standard);
                }
                c.import_std = c.import_std || i.import_std;
            }
        }
    }

    /// Settings for a package's library (`kind`: Static or Shared) or one of its executables.
    Compile compile_settings(const Package& pkg, Kind kind, std::string target, bool uses_shared_lib,
                             const std::vector<std::string>& extra_deps) {
        const auto& m = pkg.m();
        const auto& l = pkg.l();
        Compile c;
        c.id = std::move(target);
        const bool member = pkg.member;
        if (kind == Kind::Shared) {
            c.defines.push_back(c.id + "_EXPORTS");
        }
        if (kind == Kind::Executable) {
            if (l.has_library()) {
                // The program links its package's library, and gets its interface.
                const auto own = own_interface(pkg, uses_shared_lib);
                c.includes = own.includes;
                c.defines.insert(c.defines.end(), own.defines.begin(), own.defines.end());
                c.standards = own.standards;
            } else {
                c.standards[m.language] = m.standard;
                for (const auto& f : pkg.features) {
                    c.defines.push_back(feature_macro(pkg.name, f) + "=1");
                }
            }
            if (l.has_src_dir) {
                c.includes.emplace_back(m.root / "src", false);
            }
            for (const auto& d : m.build.include_dirs) {
                if (!std::ranges::contains(c.includes, m.root / d, &std::pair<path, bool>::first)) {
                    c.includes.emplace_back(m.root / d, false);
                }
            }
        } else {
            const auto own = own_interface(pkg, kind == Kind::Shared);
            for (const auto& inc : own.includes) {
                if (inc.first == m.root / "include" || inc.first == export_dir(pkg)) {
                    c.includes.push_back(inc);
                }
            }
            if (l.has_src_dir) {
                c.includes.emplace_back(m.root / "src", false);
            }
            for (const auto& inc : own.includes) {
                if (!std::ranges::contains(c.includes, inc.first, &std::pair<path, bool>::first)) {
                    c.includes.push_back(inc);
                }
            }
            c.defines.insert(c.defines.end(), own.defines.begin(), own.defines.end());
            c.standards = own.standards;
        }
        use(c, pkg.deps);
        use(c, extra_deps);
        c.import_std = c.import_std || m.import_std;
        for (const auto& d : m.build.defines) {
            add_unique(c.defines, d);
        }
        // <FLAGS>: the build type's, then the standard (after the marker), then the options.
        c.flags = build_type_flags();
        c.flags.emplace_back("\x01std");
        const auto global = global_compile_flags();
        c.flags.insert(c.flags.end(), global.begin(), global.end());
        if (kind != Kind::Executable) {
            c.flags.emplace_back("-fPIC");
        }
        if (kind == Kind::Shared) {
            c.flags.emplace_back("-fvisibility=hidden");
            if (m.language == Language::Cxx) {
                c.flags.emplace_back("-fvisibility-inlines-hidden");
            }
        }
        c.flags.insert(c.flags.end(), m.build.flags.begin(), m.build.flags.end());
        // Executables get the warnings like the root's libraries (cmake_gen's emit_settings()).
        if (member || kind == Kind::Executable) {
            c.flags.emplace_back("\x01lints");
            c.lints = lint_flags(effective_lints(m));
        }
        if (member) {
            std::vector<std::string> defines;
            member_flags(c.flags, defines);
            for (const auto& d : defines) {
                add_unique(c.defines, d);
            }
        }
        if (c.import_std) {
            auto& standard = c.standards[Language::Cxx];
            standard = std::max(standard, s_.std_standard);
        }
        return c;
    }

    /// One object: its build statement and its compile_commands.json entry.
    Result<path> emit_object(const Package& pkg, const Compile& c, const path& source) {
        const auto& m = pkg.m();
        auto relative = source.lexically_relative(m.root);
        if (relative.empty() || relative.begin()->string() == "..") {
            relative = path{"abs"} / source.relative_path();
        }
        const auto object = path{"obj"} / (c.id + ".dir") / (relative.generic_string() + ".o");
        const bool c_lang = is_c_source(source);
        const auto language = c_lang ? Language::C : Language::Cxx;
        auto words = c.words(language);
        const auto info = scans_.find(source);
        const bool provides = info != scans_.end() && info->second.provides.has_value();
        std::vector<path> implicit;
        std::optional<path> bmi;
        bool modules = false;
        if (!c_lang) {
            auto closure = import_closure(pkg, source);
            if (!closure) {
                return forward_error(closure);
            }
            modules = provides || !closure->empty();
            for (const auto& name : *closure) {
                const auto provider = providers_.find(name); // import_closure() found every one
                if (provider == providers_.end()) {
                    continue;
                }
                implicit.push_back(provider->second.bmi);
                if (!gcc()) {
                    words.push_back(std::format("-fmodule-file={}={}", name, provider->second.bmi.generic_string()));
                }
            }
            if (modules && gcc()) {
                // -fdeps-format keeps the module rules out of the depfile, which Ninja couldn't read.
                words.emplace_back("-fmodules-ts");
                words.push_back("-fmodule-mapper=" + (s_.build_dir / "cx-modules.map").generic_string());
                words.emplace_back("-fdeps-format=p1689r5");
            }
            if (const auto own = provides ? providers_.find(*info->second.provides) : providers_.end();
                own != providers_.end()) {
                bmi = own->second.bmi;
            }
        }
        if (s_.profile.reproducible && gcc()) {
            words.push_back("-frandom-seed=" + object.generic_string());
        }
        const auto rule = c_lang ? "cc" : provides ? "cxx_module" : "cxx";
        line("build {}{}: {} {}{}", ninja_path(object), bmi ? " | " + ninja_path(*bmi) : std::string{}, rule,
             ninja_path(source), implicit.empty() ? std::string{} : " |" + paths(implicit));
        line("  flags = {}", command_value(words));
        if (bmi) {
            line("  bmi = {}", escape_value(bmi->generic_string()));
        }
        if (modules) {
            line("  launcher =");
        }
        // compile_commands.json: the command as the compiler sees it, without the launcher.
        json::Array args;
        args.emplace_back(c_lang ? s_.cc->program.string() : s_.cxx.program.string());
        for (const auto& w : words) {
            args.emplace_back(w);
        }
        if (provides) {
            if (gcc()) {
                args.emplace_back("-x");
                args.emplace_back("c++");
            } else {
                args.emplace_back("-x");
                args.emplace_back("c++-module");
                args.emplace_back("-fmodule-output=" + bmi->generic_string());
            }
        }
        for (const auto* w : {"-o", "", "-c"}) {
            args.emplace_back(std::string_view{w}.empty() ? object.generic_string() : std::string{w});
        }
        args.emplace_back(source.generic_string());
        json::Value entry{json::Object{}};
        entry.set("directory", s_.build_dir.generic_string());
        entry.set("arguments", std::move(args));
        entry.set("file", source.generic_string());
        entry.set("output", object.generic_string());
        commands_.push_back(std::move(entry));
        return object;
    }

    Result<std::vector<path>> emit_objects(const Package& pkg, const Compile& c, const std::vector<path>& sources) {
        std::vector<path> out;
        for (const auto& src : sources) {
            auto object = emit_object(pkg, c, src);
            if (!object) {
                return forward_error(object);
            }
            out.push_back(std::move(*object));
        }
        return out;
    }

    [[nodiscard]] std::string library_file(const Package& pkg, bool shared) const {
        const auto id = to_identifier(pkg.name);
        if (!shared) {
            return "lib" + id + ".a";
        }
        return "lib" + id + (s_.apple ? ".dylib" : ".so");
    }

    /// The libraries an executable or shared library links from `deps`: dependents before their dependencies.
    [[nodiscard]] std::vector<std::reference_wrapper<const Package>>
    link_closure(const std::vector<std::string>& deps) const {
        std::set<std::string> seen;
        std::vector<std::string> todo = deps;
        while (!todo.empty()) {
            const auto name = todo.back();
            todo.pop_back();
            if (!seen.insert(name).second) {
                continue;
            }
            const auto it = std::ranges::find(packages_, name, &Package::name);
            if (it != packages_.end()) {
                todo.insert(todo.end(), it->deps.begin(), it->deps.end());
            }
        }
        std::vector<std::reference_wrapper<const Package>> out;
        for (const auto& pkg : packages_) {
            if (seen.contains(pkg.name)) {
                out.emplace_back(pkg);
            }
        }
        std::ranges::sort(out, [](const Package& a, const Package& b) { return a.order > b.order; });
        return out;
    }

    /// The link line after the objects: libraries, then their `link-libraries`.
    void link_inputs(const Package& self, const std::vector<std::reference_wrapper<const Package>>& closure,
                     std::vector<path>& inputs, std::vector<std::string>& options,
                     std::vector<std::string>& libs) const {
        const auto add_settings = [&](const Manifest& m) {
            for (const auto& f : m.build.link_flags) {
                add_unique(options, f);
            }
            for (const auto& lib : m.build.link_libraries) {
                const bool is_path = lib.find('/') != std::string::npos || lib.find('\\') != std::string::npos;
                const auto item = lib.starts_with('-') || is_path ? lib : "-l" + lib;
                if (!std::ranges::contains(libs, item)) {
                    libs.push_back(item);
                }
            }
        };
        add_settings(self.m());
        for (const auto& pkg : closure) {
            if (pkg.get().static_lib) {
                inputs.push_back(*pkg.get().static_lib);
            }
            add_settings(pkg.get().m());
        }
        const bool uses_std =
            self.m().import_std || std::ranges::any_of(closure, [](const Package& p) { return p.m().import_std; });
        if (uses_std && s_.std_module) {
            for (const auto& object : s_.std_module->objects) {
                inputs.push_back(object);
            }
        }
    }

    [[nodiscard]] std::string linker(const Package& pkg) const {
        const bool cxx = pkg.m().language == Language::Cxx || pkg.l().uses_cxx || !s_.cc;
        return command_value({cxx ? s_.cxx.program.string() : s_.cc->program.string()});
    }

    Result<void> emit_package(Package& pkg) {
        const auto& m = pkg.m();
        const auto& l = pkg.l();
        line("# --- {} v{}{}", pkg.name, m.version, pkg.member ? (members_.size() > 1 ? " (member)" : " (root)") : "");
        if (!l.compiles_library()) {
            line("");
            return {};
        }
        const auto id = to_identifier(pkg.name);
        const auto kind = pkg.member ? m.library_kind : LibraryKind::Static;
        const auto dir = pkg.member ? s_.output_dir : s_.build_dir / "deps";
        // Every compiled library gets <name>/export.h(pp), as with CMake.
        output_.files.emplace_back(
            export_dir(pkg) / pkg.name / (m.language == Language::C ? "export.h" : "export.hpp"),
            export_header(id, library_target(pkg.name) + (kind == LibraryKind::Both ? "_shared" : "") + "_EXPORTS"));
        std::vector<path> sources = l.library_sources;
        for (const auto& unit : l.module_units) {
            if (!std::ranges::contains(sources, unit)) {
                sources.push_back(unit);
            }
        }
        if (kind != LibraryKind::Shared) {
            const auto c = compile_settings(pkg, Kind::Static, library_target(pkg.name), false, {});
            auto objects = emit_objects(pkg, c, sources);
            if (!objects) {
                return forward_error(objects);
            }
            const auto file = dir / library_file(pkg, false);
            line("build {}: archive{}", ninja_path(file), paths(*objects));
            line("  arflags = {}", s_.profile.reproducible && !s_.apple ? "qcsD" : "qcs");
            line("build {}: phony {}", library_target(pkg.name), ninja_path(file));
            pkg.static_lib = file;
            if (pkg.member) {
                defaults_.push_back(file);
            }
        }
        if (kind != LibraryKind::Static) {
            const auto target = library_target(pkg.name) + (kind == LibraryKind::Both ? "_shared" : "");
            const auto c = compile_settings(pkg, Kind::Shared, target, true, {});
            auto objects = emit_objects(pkg, c, sources);
            if (!objects) {
                return forward_error(objects);
            }
            const auto file = s_.output_dir / library_file(pkg, true);
            std::vector<path> inputs = *objects;
            std::vector<std::string> options;
            std::vector<std::string> libs;
            link_inputs(pkg, link_closure(pkg.deps), inputs, options, libs);
            auto flags = global_link_flags(false);
            flags.insert(flags.end(), options.begin(), options.end());
            flags.insert(flags.end(), s_.profile.link_flags.begin(), s_.profile.link_flags.end());
            if (s_.apple) {
                flags.insert(flags.end(), {"-dynamiclib", "-install_name", "@rpath/" + library_file(pkg, true)});
            } else {
                flags.insert(flags.end(), {"-shared", "-Wl,-soname," + library_file(pkg, true)});
            }
            line("build {}: link{}", ninja_path(file), paths(inputs));
            line("  linker = {}", linker(pkg));
            line("  ldflags = {}", command_value(flags));
            line("  libs = {}", command_value(libs));
            line("  what = CXX shared library");
            line("build {}: phony {}", target, ninja_path(file));
            pkg.shared_lib = file;
            defaults_.push_back(file);
            install_ += std::format("bin\t{}\tlib\n", file.generic_string());
        }
        line("");
        return {};
    }

    [[nodiscard]] std::string test_name(const Package& pkg, const Target& t) const {
        return members_.size() > 1 ? pkg.name + "/" + t.name : t.name;
    }

    Result<void> emit_executable(const Package& pkg, const Target& t) {
        const auto& m = pkg.m();
        const auto& l = pkg.l();
        if (!features_enabled(t, pkg.features) || t.kind == Target::Kind::Fuzz) {
            return {};
        }
        const auto target = executable_target(pkg.name, t, members_.size() > 1);
        const bool use_shared = m.library_kind == LibraryKind::Both && l.compiles_library();
        const bool shared_lib = m.library_kind != LibraryKind::Static && l.compiles_library();
        const auto& extra = t.kind == Target::Kind::Bin ? std::vector<std::string>{} : pkg.dev_deps;
        const auto c = compile_settings(pkg, Kind::Executable, target, use_shared, extra);
        auto objects = emit_objects(pkg, c, t.sources);
        if (!objects) {
            return forward_error(objects);
        }
        const std::string_view subdir = t.kind == Target::Kind::Example ? "examples"
                                        : t.kind == Target::Kind::Bench ? "benches"
                                                                        : "";
#ifdef _WIN32
        const std::string exe = t.name + ".exe";
#else
        const std::string exe = t.name;
#endif
        const auto file = t.kind == Target::Kind::Test ? s_.build_dir / target
                          : subdir.empty()             ? s_.output_dir / exe
                                                       : s_.output_dir / subdir / exe;
        std::vector<path> inputs = *objects;
        if (l.compiles_library()) {
            const auto& lib = use_shared || m.library_kind == LibraryKind::Shared ? pkg.shared_lib : pkg.static_lib;
            if (lib) {
                inputs.push_back(*lib);
            }
        }
        auto deps = pkg.deps;
        deps.insert(deps.end(), extra.begin(), extra.end());
        std::vector<std::string> options;
        std::vector<std::string> libs;
        link_inputs(pkg, link_closure(deps), inputs, options, libs);
        auto flags = global_link_flags(true);
        flags.insert(flags.end(), options.begin(), options.end());
        flags.insert(flags.end(), s_.profile.link_flags.begin(), s_.profile.link_flags.end());
        if (shared_lib) {
            // The package's shared library next to the program, and in ../lib once installed.
            const std::string origin = s_.apple ? "@loader_path" : "$ORIGIN";
            const auto here = subdir.empty() || t.kind == Target::Kind::Test ? origin : origin + "/..";
            if (t.kind == Target::Kind::Test) {
                flags.push_back("-Wl,-rpath," + s_.output_dir.generic_string());
            } else {
                flags.push_back(std::format("-Wl,-rpath,{}", here));
                flags.push_back(std::format("-Wl,-rpath,{}/../lib", origin));
            }
        }
        line("build {}: link{}", ninja_path(file), paths(inputs));
        line("  linker = {}", linker(pkg));
        line("  ldflags = {}", command_value(flags));
        line("  libs = {}", command_value(libs));
        line("  what = CXX executable");
        line("build {}: phony {}", target, ninja_path(file));
        switch (t.kind) {
        case Target::Kind::Bin:
            defaults_.push_back(file);
            install_ += std::format("bin\t{}\tbin\n", file.generic_string());
            break;
        case Target::Kind::Example: groups_[std::string{cmake_target_examples()}].push_back(file); break;
        case Target::Kind::Bench: groups_[std::string{cmake_target_benches()}].push_back(file); break;
        case Target::Kind::Test: {
            groups_[std::string{cmake_target_tests()}].push_back(file);
            std::string command;
            for (const auto& word : s_.runner) {
                command += " " + bracket(word);
            }
            const auto name = test_name(pkg, t);
            ctest_ += std::format("add_test({}{} {})\n", bracket(name), command, bracket(file.generic_string()));
            ctest_ += std::format("set_tests_properties({} PROPERTIES WORKING_DIRECTORY {})\n", bracket(name),
                                  bracket(m.root.generic_string()));
            break;
        }
        case Target::Kind::Fuzz: break;
        }
        line("");
        return {};
    }

    static std::string_view cmake_target_tests() { return kTestsTarget; }
    static std::string_view cmake_target_examples() { return kExamplesTarget; }
    static std::string_view cmake_target_benches() { return kBenchesTarget; }

    void finish() {
        line("# --- groups");
        for (const auto name : {kTestsTarget, kExamplesTarget, kBenchesTarget, kFuzzTarget}) {
            line("build {}: phony{}", name, paths(groups_[std::string{name}]));
        }
        // What `cx check` builds before checking: the module interfaces importers need.
        std::vector<path> own_bmis;
        for (const auto& [name, provider] : providers_) {
            if (!provider.package.empty()) {
                own_bmis.push_back(provider.bmi);
            }
        }
        line("build {}: phony{}", kCheckTarget, paths(own_bmis));
        line("");
        line("default{}", defaults_.empty() ? std::string{" "} + std::string{kCheckTarget} : paths(defaults_));
        output_.build_ninja = std::move(out_);
        output_.compile_commands = json::Value{std::move(commands_)}.pretty() + "\n";
        output_.ctest_file = "# Generated by cx (the Ninja backend): the tests ctest runs.\n" + ctest_;
        output_.install_list = std::move(install_);
    }
};

} // namespace

Result<Backend> parse_backend(std::string_view text) {
    if (text == "cmake") {
        return Backend::CMake;
    }
    if (text == "ninja") {
        return Backend::Ninja;
    }
    if (text == "auto") {
        return Backend::Auto;
    }
    return fail("unknown build backend `{}`: use \"cmake\", \"ninja\" or \"auto\"", text);
}

std::optional<std::string> unsupported(const Resolution& resolution,
                                       const std::map<std::string, PackageLayout>& layouts, const Profile& profile,
                                       const Toolchain& toolchain, const Request& request) {
    if (windows_host()) {
        return std::string{"the Ninja backend doesn't support Windows yet"};
    }
    for (const auto& pkg : resolution.packages) {
        switch (pkg.kind) {
        case ResolvedPackage::Kind::Native: break;
        case ResolvedPackage::Kind::System:
            return std::format("dependency `{}` is a {} dependency", pkg.name,
                               pkg.declaration.system.pkg_config ? "pkg-config" : "system");
        case ResolvedPackage::Kind::Vcpkg: return std::format("dependency `{}` is a vcpkg port", pkg.name);
        case ResolvedPackage::Kind::Conan: return std::format("dependency `{}` is a Conan package", pkg.name);
        case ResolvedPackage::Kind::Xmake: return std::format("dependency `{}` is an xmake package", pkg.name);
        case ResolvedPackage::Kind::CMake: return std::format("dependency `{}` is a plain CMake project", pkg.name);
        case ResolvedPackage::Kind::Configure:
        case ResolvedPackage::Kind::SCons:
            return std::format("dependency `{}` is built with its own build system", pkg.name);
        }
    }
    std::vector<std::pair<std::string, std::reference_wrapper<const Manifest>>> manifests;
    if (!resolution.root.is_workspace_resolution()) {
        manifests.emplace_back(resolution.root.name, std::cref(resolution.root));
    }
    for (const auto& pkg : resolution.packages) {
        if (pkg.manifest) {
            manifests.emplace_back(pkg.name, std::cref(*pkg.manifest));
        }
    }
    const auto members = resolution.root.is_workspace_resolution() ? resolution.root.workspace_members
                                                                   : std::vector<std::string>{resolution.root.name};
    for (const auto& [name, manifest] : manifests) {
        const auto& m = manifest.get();
        if (m.cmake_build) {
            return std::format("`{}` sets `build = \"cmake\"`", name);
        }
        if (fs::is_regular_file(m.root / "build.cmake")) {
            return std::format("`{}` has a `build.cmake`", name);
        }
        if (!m.generators.empty()) {
            return std::format("`{}` has `[[generate]]` steps", name);
        }
        if (!m.resources.empty()) {
            return std::format("`{}` has `[[resource]]` files", name);
        }
        const bool member = std::ranges::contains(members, name);
        if (member && !m.build.precompiled_headers.empty()) {
            return std::format("`{}` uses `build.precompiled-headers`", name);
        }
        if (member && m.build.unity) {
            return std::format("`{}` sets `build.unity`", name);
        }
        const auto layout = layouts.find(name);
        if (m.build.sycl) {
            return std::format("`{}` uses SYCL ([build.sycl])", name);
        }
        if (layout != layouts.end() && (layout->second.uses_cuda || layout->second.uses_hip)) {
            return std::format("`{}` has {} sources", name, layout->second.uses_cuda ? "CUDA" : "HIP");
        }
        if (layout != layouts.end() && member) {
            for (const auto& t : layout->second.targets) {
                if (t.kind == Target::Kind::Test && t.harness && *t.harness != "none") {
                    return std::format("`{}` lists test cases with `[test] framework`", name);
                }
            }
            if (m.library_kind == LibraryKind::Both && !layout->second.module_units.empty()) {
                return std::format("`{}` has module units and `lib.kind = \"both\"`", name);
            }
        }
    }
    if (!build_tools(resolution).empty()) {
        return std::string{"the build has build-dependencies"};
    }
    if (profile.coverage) {
        return std::string{"coverage builds use CMake"};
    }
    if (profile.fuzz) {
        return std::string{"fuzzing builds use CMake"};
    }
    if (profile.unity) {
        return std::format("profile `{}` sets `unity`", profile.name);
    }
    if (toolchain.toolchain_file) {
        return std::string{"the target uses a CMake toolchain file"};
    }
    if (!toolchain.cmake_defines.empty()) {
        return std::string{"the target sets `cmake-defines`"};
    }
    if (toolchain.compiler.family == compilers::Family::Msvc) {
        return std::string{"MSVC builds use CMake"};
    }
    if (request.install_lib) {
        return std::string{"`cx install --lib` installs the library with CMake's package files"};
    }
    if (request.artifact_cache) {
        return std::string{"`build.artifact-cache` is on"};
    }
    if (request.artifact_store) {
        return std::string{"`build.artifact-store` is set"};
    }
    if (request.firmware) {
        return std::string{"the target has firmware settings (`[target.<...>.build]`)"};
    }
    return std::nullopt;
}

std::optional<std::string> unsupported_compiler(const std_module::Compiler& compiler) {
    switch (compiler.kind) {
    case std_module::Kind::Gcc:
    case std_module::Kind::Clang:
    case std_module::Kind::AppleClang: return std::nullopt;
    case std_module::Kind::Msvc:
    case std_module::Kind::Other: break;
    }
    return std::format("the compiler `{}` is {}, and the Ninja backend supports GCC and Clang",
                       compiler.program.string(), compiler.describe());
}

Result<Output> generate(const Resolution& resolution, const std::map<std::string, PackageLayout>& layouts,
                        const Settings& settings) {
    return Writer{resolution, layouts, settings}.run();
}

ModuleInfo scan_modules(std::string_view text) { return ModuleScanner{text}.run(); }

std::string export_header(std::string_view id, std::string_view define_symbol) {
    const auto u = upper(id);
    return std::format(R"(
#ifndef {0}_EXPORT_H
#define {0}_EXPORT_H

#ifdef {0}_STATIC_DEFINE
#  define {0}_EXPORT
#  define {0}_NO_EXPORT
#else
#  ifndef {0}_EXPORT
#    ifdef {1}
        /* We are building this library */
#      define {0}_EXPORT __attribute__((visibility("default")))
#    else
        /* We are using this library */
#      define {0}_EXPORT __attribute__((visibility("default")))
#    endif
#  endif

#  ifndef {0}_NO_EXPORT
#    define {0}_NO_EXPORT __attribute__((visibility("hidden")))
#  endif
#endif

#ifndef {0}_DEPRECATED
#  define {0}_DEPRECATED __attribute__ ((__deprecated__))
#endif

#ifndef {0}_DEPRECATED_EXPORT
#  define {0}_DEPRECATED_EXPORT {0}_EXPORT {0}_DEPRECATED
#endif

#ifndef {0}_DEPRECATED_NO_EXPORT
#  define {0}_DEPRECATED_NO_EXPORT {0}_NO_EXPORT {0}_DEPRECATED
#endif

/* NOLINTNEXTLINE(readability-avoid-unconditional-preprocessor-if) */
#if 0 /* DEFINE_NO_DEPRECATED */
#  ifndef {0}_NO_DEPRECATED
#    define {0}_NO_DEPRECATED
#  endif
#endif

#endif /* {0}_EXPORT_H */
)",
                       u, define_symbol);
}

std::string shell_quote(std::string_view word) {
    const bool plain = !word.empty() && std::ranges::all_of(word, [](unsigned char c) {
        return std::isalnum(c) != 0 || c == '-' || c == '_' || c == '.' || c == '/' || c == '=' || c == ':' ||
               c == ',' || c == '+' || c == '@' || c == '%';
    });
    if (plain) {
        return std::string{word};
    }
    std::string out = "'";
    for (char c : word) {
        out += c == '\'' ? std::string{"'\\''"} : std::string(1, c);
    }
    return out + "'";
}

} // namespace cx::ninja_gen

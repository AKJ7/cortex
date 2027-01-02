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
#include "cx/buildsys/cache.hpp"
#include "cx/buildsys/cmake_gen.hpp"
#include "cx/buildsys/lints.hpp"
#include "cx/buildsys/resources.hpp"
#include "cx/formats/json.hpp"
#include "cx/formats/sha256.hpp"
#include "cx/support/fs.hpp"
#include "cx/support/process.hpp"
#include "cx/support/term.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdlib>
#include <format>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <variant>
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

template <typename T>
void add_unique(std::vector<T>& list, const T& item) {
    if (!std::ranges::contains(list, item)) {
        list.push_back(item);
    }
}

/// Appends `more` to a link line. What both have stays only in `more`: a static library must come after
/// everything that uses it, and `more` is in an order that links. Repeats within `more` stay, since
/// static libraries that use each other need them.
template <typename T>
void append_link_order(std::vector<T>& line, const std::vector<T>& more) {
    std::erase_if(line, [&](const T& item) { return std::ranges::contains(more, item); });
    line.insert(line.end(), more.begin(), more.end());
}

/// A precompiled header of one target, as CMake's `target_precompile_headers` builds it.
struct Pch {
    /** The language whose sources use it (the package's). */
    Language language = Language::Cxx;
    /** What its users add: `-Winvalid-pch` and the `-include` options. */
    std::vector<std::string> words;
    /** The header and the compiled header, which its users' objects depend on. */
    std::vector<path> files;
    /** MSVC's `/Yc` object, which the target that built the header links. */
    std::optional<path> object = std::nullopt;
    /** MSVC's program database (`/Fd`): cl refuses a precompiled header made with another one. */
    std::optional<path> pdb = std::nullopt;
};

using build_model::PlannedTarget;

/// A module some source provides, and the file importers read.
struct Provider {
    path bmi;
    std::string package;
    path source;
    std::vector<std::string> imports;
    /** The target that compiles it: `kind = "both"` compiles a module once per library, with its flags. */
    std::string target = {};
};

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

/// The dyndep file of P1689 mode, in the build directory.
constexpr std::string_view kDyndepFile = "cx-modules.dd";

class Writer {
public:
    Writer(const build_model::Plan& plan, const Settings& settings) : plan_(plan), s_(settings) {}

    Result<Output> run() {
        if (auto scanned = scan(); !scanned) {
            return forward_error(scanned);
        }
        // `<package>/resources.h(pp)`, whose resource_dir() finds the files relative to the program.
        for (const auto& h : plan_.resource_headers) {
            output_.files.emplace_back(s_.build_dir / "cx_resources" / to_identifier(h.package) / h.package /
                                           resources::header_name(h.language),
                                       resources::header(h.package, h.language, h.member));
        }
        for (const auto& [source, dir] : plan_.installed_resources) {
            install_ += std::format("bin\t{}\t{}\n", source.generic_string(), dir);
        }
        rules();
        if (auto generated = emit_generators(); !generated) {
            return forward_error(generated);
        }
        emit_cmake_build();
        for (const auto& t : plan_.targets) {
            if (auto emitted = emit_target(t); !emitted) {
                return forward_error(emitted);
            }
        }
        finish();
        return std::move(output_);
    }

private:
    const build_model::Plan& plan_;
    const Settings& s_;
    /** The providers of each module: one, or one per library target of a `kind = "both"` package. */
    std::map<std::string, std::vector<Provider>> providers_;
    /** Some module has several providers: GCC then gets a mapper file per target. */
    bool per_target_mappers_ = false;
    std::set<std::string> mappers_written_;
    std::map<path, ModuleInfo> scans_;
    std::string out_;
    json::Array commands_;
    std::string ctest_;
    std::string install_;
    Output output_;
    std::vector<path> defaults_;
    std::map<std::string, std::vector<path>> groups_;
    /** Every `[[generate]]` output, for `cx_check_prepare`. */
    std::vector<path> generated_;
    /** The `[[generate]]` outputs of each package. */
    std::map<std::string, std::vector<path>> generated_by_;
    /** The test-case scripts CTestTestfile.cmake includes at its end, as CMake's TEST_INCLUDE_FILES. */
    std::vector<path> test_includes_;
    /** The file each library or program target builds. */
    std::map<std::string, path> files_;
    /** `[[resource]]` files copied next to programs: destination to (source, package). */
    std::map<path, std::pair<path, std::string>> copied_;
    /** The DLL (or shared object) each shared library target builds; files_ has what users link. */
    std::map<std::string, path> dlls_;
    /** The precompiled header each target built, for the targets that reuse it. */
    std::map<std::string, Pch> pchs_;
    /** The artifact-cache entry a library is stored as once built, which links wait for. */
    std::map<std::string, path> stores_;
    /** The artifact-cache directories of this build, for the remote artifact store. */
    std::vector<path> artifact_dirs_;
    /** P1689 mode with modules in the build: scans and a dyndep file instead of the textual scan. */
    bool dyndep_ = false;
    std::vector<path> ddi_files_;
    std::vector<path> modmaps_;
    /** The objects of module units, which `cx check` builds first in P1689 mode. */
    std::vector<path> module_objects_;

    [[nodiscard]] bool clang() const {
        return s_.cxx.kind == std_module::Kind::Clang || s_.cxx.kind == std_module::Kind::AppleClang;
    }
    [[nodiscard]] bool gcc() const { return s_.cxx.kind == std_module::Kind::Gcc; }
    [[nodiscard]] bool msvc() const { return s_.cxx.kind == std_module::Kind::Msvc; }

    /// A command's words as one Ninja value: POSIX shell quoting, or Windows' (Ninja runs
    /// commands without a shell there).
    [[nodiscard]] std::string q(const std::vector<std::string>& words) const {
        if (!s_.windows) {
            return command_value(words);
        }
        std::string out;
        for (const auto& w : words) {
            out += (out.empty() ? "" : " ") + process::windows_quote(w);
        }
        return escape_value(out);
    }

    [[nodiscard]] std::string object_suffix() const { return msvc() ? ".obj" : ".o"; }

    static bool is_module_unit(const PlannedTarget& t, const path& file) {
        return std::ranges::any_of(t.sources, [&](const build_model::Source& s) {
            return s.file == file && s.kind == build_model::Source::Kind::ModuleUnit;
        });
    }

    template <typename... Args>
    void line(std::format_string<Args...> fmt, Args&&... args) {
        out_ += std::format(fmt, std::forward<Args>(args)...);
        out_ += '\n';
    }

    [[nodiscard]] path export_dir(std::string_view package) const {
        return s_.build_dir / "cx_export" / to_identifier(package);
    }

    /// A target's own directory for generated files, named as CMake names it.
    [[nodiscard]] path target_dir(std::string_view id) const {
        return s_.build_dir / "CMakeFiles" / (std::string{id} + ".dir");
    }

    [[nodiscard]] path resolve(const build_model::Include& inc) const {
        return inc.in_build_tree ? s_.build_dir / inc.dir : inc.dir;
    }

    /// Every source that may import modules, and the modules each package provides.
    Result<void> scan() {
        const bool any = std::ranges::any_of(plan_.targets, [](const PlannedTarget& t) {
            return t.settings.import_std.has_value() ||
                   std::ranges::any_of(t.sources, [](const build_model::Source& s) {
                       return s.kind == build_model::Source::Kind::ModuleUnit;
                   });
        });
        if (!any) {
            return {};
        }
        if (s_.p1689) {
            dyndep_ = true; // the compilers scan while Ninja runs (collate())
            return {};
        }
        const auto read = [&](const path& file) -> Result<void> {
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
            scans_.emplace(file, std::move(info));
            return {};
        };
        for (const auto& t : plan_.targets) {
            if (t.skipped) {
                continue;
            }
            for (const auto& src : t.sources) {
                if (auto r = read(src.file); !r) {
                    return r;
                }
                const auto info = scans_.find(src.file);
                if (info == scans_.end() || !info->second.provides) {
                    continue;
                }
                auto& list = providers_[*info->second.provides];
                if (!list.empty() && (list.front().package != t.package || list.front().source != src.file)) {
                    return fail("both `{}` and `{}` provide the module `{}`", list.front().source.string(),
                                src.file.string(), *info->second.provides);
                }
                if (!std::ranges::contains(list, t.id, &Provider::target)) {
                    list.push_back(Provider{.bmi = {},
                                            .package = t.package,
                                            .source = src.file,
                                            .imports = info->second.imports,
                                            .target = t.id});
                }
            }
        }
        // One BMI per module, below `modules/<target>/` when a package compiles it twice.
        for (auto& [name, list] : providers_) {
            auto file = name;
            std::ranges::replace(file, ':', '-');
            file += gcc() ? ".gcm" : msvc() ? ".ifc" : ".pcm";
            per_target_mappers_ = per_target_mappers_ || list.size() > 1;
            for (auto& provider : list) {
                provider.bmi = list.size() > 1 ? s_.build_dir / "modules" / provider.target / file
                                               : s_.build_dir / "modules" / file;
            }
        }
        if (s_.std_module) {
            for (const auto& [name, bmi] : s_.std_module->bmis) {
                auto& list = providers_[name];
                if (list.empty()) {
                    list.push_back(Provider{.bmi = bmi, .package = "", .source = {}, .imports = {}});
                }
            }
            if (auto& compat = providers_["std.compat"]; !compat.empty()) {
                compat.front().imports = {"std"};
            }
        }
        if (gcc() && !per_target_mappers_) {
            std::vector<std::pair<std::string, path>> map;
            for (const auto& [name, list] : providers_) {
                if (!list.empty()) {
                    map.emplace_back(name, list.front().bmi);
                }
            }
            output_.files.emplace_back(s_.build_dir / "cx-modules.map", std_module::gcc_mapper(map));
        }
        return {};
    }

    /// The provider of a module that a target reads: its own, else the one of a library it links.
    [[nodiscard]] std::optional<std::reference_wrapper<const Provider>> provider_for(const std::string& name,
                                                                                     const PlannedTarget& t) const {
        const auto it = providers_.find(name);
        if (it == providers_.end() || it->second.empty()) {
            return std::nullopt;
        }
        const auto& list = it->second;
        if (list.size() == 1) {
            return std::cref(list.front());
        }
        if (const auto own = std::ranges::find(list, t.id, &Provider::target); own != list.end()) {
            return std::cref(*own);
        }
        const auto closure = build_model::link_closure(plan_, t);
        for (const auto& id : closure) {
            if (const auto linked = std::ranges::find(list, id, &Provider::target); linked != list.end()) {
                return std::cref(*linked);
            }
        }
        return std::cref(list.front());
    }

    /// GCC's module mapper for a target: the global one, or the target's own when modules have
    /// several providers.
    [[nodiscard]] path gcc_mapper_for(const PlannedTarget& t) {
        if (!per_target_mappers_) {
            return s_.build_dir / "cx-modules.map";
        }
        auto file = s_.build_dir / ("cx-modules-" + t.id + ".map");
        if (mappers_written_.insert(t.id).second) {
            std::vector<std::pair<std::string, path>> map;
            for (const auto& [name, list] : providers_) {
                if (const auto provider = provider_for(name, t)) {
                    map.emplace_back(name, provider->get().bmi);
                }
            }
            output_.files.emplace_back(file, std_module::gcc_mapper(map));
        }
        return file;
    }

    /// The modules a source imports, directly and through the modules it imports.
    Result<std::vector<std::string>> import_closure(const PlannedTarget& t, const path& source) const {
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
            const auto provider = provider_for(name, t);
            if (!provider) {
                if (name == "std" || name == "std.compat") {
                    return fail("`{}` imports `{}`, but `{}` doesn't set `import-std = true`; add it to `[package]` "
                                "in `{}`",
                                source.string(), name, t.package, t.manifest.string());
                }
                return fail("`{}` imports the module `{}`, which no package of the build provides", source.string(),
                            name);
            }
            out.push_back(name);
            todo.insert(todo.end(), provider->get().imports.begin(), provider->get().imports.end());
        }
        std::ranges::sort(out);
        return out;
    }

    void rules() {
        line("# Generated by cx from {}. Do not edit: changes are overwritten on every build.",
             plan_.manifest.generic_string());
        // Implicit outputs need 1.7, dyndep 1.10. Asking for no more than the build uses keeps samurai working: it
        // implements both but reports 1.9 (Alpine's `ninja`).
        line("ninja_required_version = {}", dyndep_ ? "1.10" : "1.7");
        line("");
        line("cxx = {}", q({s_.cxx.program.string()}));
        if (s_.scan_deps) {
            line("scandeps = {}", q({s_.scan_deps->string()}));
        }
        if (s_.cc) {
            line("cc = {}", q({s_.cc->program.string()}));
        }
        line("ar = {}", q({s_.ar.string()}));
        // The compilers behind the compiler cache, if any. Windows refuses a command that starts with a space, so
        // there is no variable for the launcher alone.
        const auto launched = [&](std::string_view compiler) {
            return s_.launcher.empty() ? std::format("${}", compiler) : std::format("{} ${}", q({s_.launcher}), compiler);
        };
        line("run_cxx = {}", launched("cxx"));
        if (s_.cc) {
            line("run_cc = {}", launched("cc"));
        }
        line("");
        if (msvc()) {
            msvc_rules();
        } else {
            gcc_rules();
        }
        line("rule generate");
        line("  command = $cmd");
        line("  description = $what");
        line("");
        if (s_.objcopy) {
            line("rule objcopy");
            line("  command = {} -O $format $in $out", q({s_.objcopy->string()}));
            line("  description = Writing $out");
            line("");
        }
        gpu_rules();
        line("rule cmake_external");
        line("  command = $cmd");
        line("  description = Building the plain CMake dependencies");
        line("  restat = 1");
        line("");
        if (s_.windows) {
            // An artifact-cache entry and DLL copies, done by cx itself: Windows has no POSIX tools.
            line("rule store_artifact");
            line("  command = {} __store-artifact $dir $name $lib $header", q({s_.cx_program.string()}));
            line("  description = Storing $name in the artifact cache");
            line("");
            line("rule copy_file");
            line("  command = {} __copy-file $in $out", q({s_.cx_program.string()}));
            line("  description = Copying $out");
            line("");
        } else {
            line("rule copy_file");
            line("  command = cp $in $out");
            line("  description = Copying $out");
            line("");
            // An artifact-cache entry, written beside it and renamed: a half-written entry is never used.
            line("rule store_artifact");
            line("  command = rm -rf $dir.tmp && mkdir -p $dir.tmp/export/$name && cp $lib $dir.tmp/library.a && cp "
                 "$header $dir.tmp/export/$name/ && touch $dir.tmp/cx-artifact.ok && rm -rf $dir && mv $dir.tmp $dir");
            line("  description = Storing $name in the artifact cache");
            line("");
        }
    }

    /// CUDA (nvcc, or Clang) and HIP sources, as CMake's rules compile them.
    void gpu_rules() {
        if (const auto cuda = s_.gpu.find("CUDA"); cuda != s_.gpu.end()) {
            line("cuda_compiler = {}", q({cuda->second.compiler.string()}));
            line("rule cuda");
            if (cuda->second.id == "NVIDIA") {
                line(
                    "  command = $cuda_compiler -forward-unknown-to-host-compiler $flags -MD -MT $out -MF $out.d -x cu "
                    "-c $in -o $out");
            } else {
                line("  command = $cuda_compiler $flags -MD -MT $out -MF $out.d -x cuda -c $in -o $out");
            }
            line("  depfile = $out.d");
            line("  deps = gcc");
            line("  description = Building CUDA object $out");
            line("");
        }
        if (const auto hip = s_.gpu.find("HIP"); hip != s_.gpu.end()) {
            line("hip_compiler = {}", q({hip->second.compiler.string()}));
            line("rule hip");
            line("  command = $hip_compiler $flags -MD -MT $out -MF $out.d -o $out -x hip -c $in");
            line("  depfile = $out.d");
            line("  deps = gcc");
            line("  description = Building HIP object $out");
            line("");
        }
    }

    /// cl's rules: `/showIncludes` dependencies, `lib` and `link` (with a response file: Windows
    /// command lines are short).
    void msvc_rules() {
        line("msvc_deps_prefix = Note: including file:");
        line("linker_program = {}", q({msvc_linker().string()}));
        line("");
        for (const auto& [rule, compiler, language, what] :
             {std::tuple{"cc", "cc", "/TC", "C"}, std::tuple{"cxx", "cxx", "/TP", "CXX"}}) {
            if (std::string_view{compiler} == "cc" && !s_.cc) {
                continue;
            }
            line("rule {}", rule);
            line("  command = $run_{} /nologo {} $flags /showIncludes /Fo$out /Fd$pdb /FS -c $in", compiler,
                 language);
            line("  deps = msvc");
            line("  description = Building {} object $out", what);
            line("");
        }
        // Module interface units: the object and the IFC importers read (`/reference`).
        line("rule cxx_module");
        line("  command = $cxx /nologo /TP $flags /showIncludes /interface /ifcOutput $bmi /Fo$out /Fd$pdb /FS -c "
             "$in");
        line("  deps = msvc");
        line("  description = Building CXX object $out");
        line("");
        if (dyndep_) {
            line("rule scan_cxx");
            line("  command = $cxx /nologo /TP $flags /showIncludes /scanDependencies $out /Fo$obj -c $in");
            line("  deps = msvc");
            line("  description = Scanning $in for C++ module dependencies");
            line("");
            line("rule collate");
            line("  command = $cmd @$out.rsp");
            line("  rspfile = $out.rsp");
            line("  rspfile_content = $in_newline");
            line("  description = Collating C++ module dependencies");
            line("  restat = 1");
            line("");
            line("rule cxx_dyndep");
            line("  command = $cxx /nologo /TP $flags $x /showIncludes /Fo$out /Fd$pdb /FS -c $in");
            line("  deps = msvc");
            line("  description = Building CXX object $out");
            line("");
        }
        line("rule archive");
        line("  command = $ar /nologo $arflags /out:$out @$out.rsp");
        line("  rspfile = $out.rsp");
        line("  rspfile_content = $in_newline");
        line("  description = Linking CXX static library $out");
        line("");
        line("rule link");
        line("  command = $linker_program /nologo @$out.rsp /out:$out $ldflags");
        line("  rspfile = $out.rsp");
        line("  rspfile_content = $in_newline $libs");
        line("  description = Linking $what $out");
        line("");
    }

    /// `lib.exe`'s flags: IPO objects need `/LTCG`; reproducible archives `/Brepro`.
    [[nodiscard]] std::vector<std::string> msvc_archive_flags() const {
        std::vector<std::string> out;
        if (s_.profile.lto) {
            out.emplace_back("/LTCG");
        }
        if (s_.profile.reproducible) {
            out.emplace_back("/Brepro");
        }
        return out;
    }

    /// `link.exe`: the toolchain's (Settings::linker), else next to cl.
    [[nodiscard]] path msvc_linker() const {
        return s_.linker ? *s_.linker : s_.cxx.program.parent_path() / "link.exe";
    }

    void gcc_rules() {
        for (const auto& [rule, compiler, what] : {std::tuple{"cc", "cc", "C"}, std::tuple{"cxx", "cxx", "CXX"}}) {
            if (std::string_view{compiler} == "cc" && !s_.cc) {
                continue;
            }
            line("rule {}", rule);
            line("  command = $run_{} $flags -MD -MT $out -MF $out.d -o $out -c $in", compiler);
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
        if (dyndep_) {
            line("rule scan_cxx");
            if (gcc()) {
                line("  command = $cxx $flags -E -x c++ $in -MT $out -MD -MF $out.d -fmodules-ts -fdeps-file=$out "
                     "-fdeps-target=$obj -fdeps-format=p1689r5 -o $out.i");
            } else {
                line("  command = $scandeps -format=p1689 -- $cxx $flags -x c++ $in -c -o $obj -MT $out -MD -MF $out.d "
                     "> $out.tmp && mv $out.tmp $out");
            }
            line("  depfile = $out.d");
            line("  deps = gcc");
            line("  description = Scanning $in for C++ module dependencies");
            line("");
            line("rule collate");
            line("  command = $cmd @$out.rsp");
            line("  rspfile = $out.rsp");
            line("  rspfile_content = $in_newline");
            line("  description = Collating C++ module dependencies");
            line("  restat = 1");
            line("");
            line("rule cxx_dyndep");
            line("  command = $cxx $flags $x -MD -MT $out -MF $out.d -o $out -c $in");
            line("  depfile = $out.d");
            line("  deps = gcc");
            line("  description = Building CXX object $out");
            line("");
        }
    }

    /// The build type's flags, which CMake also passes when linking.
    [[nodiscard]] std::vector<std::string> build_type_flags() const {
        if (s_.cmake_toolchain) {
            return {}; // part of the toolchain's flags (init_flags())
        }
        const bool release = s_.profile.cmake_build_type() == "Release";
        if (msvc()) {
            return release ? std::vector<std::string>{"/O2", "/Ob2", "/DNDEBUG"}
                           : std::vector<std::string>{"/Ob0", "/Od", "/RTC1"};
        }
        if (release) {
            return {"-O3", "-DNDEBUG"};
        }
        return {"-g"};
    }

    /// The coverage profile's instrumentation: Clang's source-based coverage, or GCC's gcov.
    [[nodiscard]] std::vector<std::string> coverage_flags() const {
        if (!s_.profile.coverage) {
            return {};
        }
        if (gcc()) {
            return {"--coverage"};
        }
        return {"-fprofile-instr-generate", "-fcoverage-mapping"};
    }

    /// CMake's MSVC runtime library and debug information format (policies CMP0091 and CMP0141).
    [[nodiscard]] std::vector<std::string> msvc_abstraction_flags() const {
        if (s_.profile.cmake_build_type() == "Release") {
            return {"-MD"};
        }
        return {"-MDd", "-Zi"};
    }

    /// CMAKE_<LANG>_FLAGS: MSVC's defaults (`/DWIN32 /D_WINDOWS`, C++: `/GR /EHsc`), then the target's.
    [[nodiscard]] std::map<Language, std::vector<std::string>> init_flags() const {
        if (s_.cmake_toolchain) {
            // CMake's own: the toolchain's, the build type's and the generated project's global flags.
            auto out = s_.cmake_toolchain->compile_flags;
            for (const auto language : {Language::C, Language::Cxx}) {
                if (!out.contains(language) && !out.empty()) {
                    out[language] = out.begin()->second;
                }
            }
            return out;
        }
        auto out = s_.target.flags_init;
        if (msvc()) {
            for (const auto language : {Language::C, Language::Cxx}) {
                std::vector<std::string> base{"/DWIN32", "/D_WINDOWS"};
                if (language == Language::Cxx) {
                    base.insert(base.end(), {"/GR", "/EHsc"});
                }
                auto& flags = out[language];
                flags.insert(flags.begin(), base.begin(), base.end());
            }
        }
        return out;
    }

    /// Flags every compile of every package gets: sanitizers, LTO, reproducible paths, colors.
    /// CMake's `-arch` on Apple Silicon (Settings::apple_arch), for compiling and linking.
    [[nodiscard]] std::vector<std::string> arch_flags() const {
        if (s_.apple_arch.empty() || !clang()) {
            return {};
        }
        return {"-arch", s_.apple_arch};
    }

    /// Clang's `--target=` for `CMAKE_<LANG>_COMPILER_TARGET` (GCC has no such option).
    [[nodiscard]] std::vector<std::string> target_option() const {
        if (s_.target.compiler_target.empty() || !clang()) {
            return {};
        }
        return {"--target=" + s_.target.compiler_target};
    }

    [[nodiscard]] std::vector<std::string> global_compile_flags() const {
        if (s_.cmake_toolchain) {
            return {}; // part of the toolchain's flags (init_flags())
        }
        if (msvc()) {
            // The generated CMake's MSVC settings: AddressSanitizer only (unsupported_with()), IPO, /Brepro.
            std::vector<std::string> out;
            if (!s_.profile.sanitizers.empty()) {
                out.emplace_back("/fsanitize=address");
            }
            if (s_.profile.lto) {
                out.emplace_back("-GL");
            }
            if (s_.profile.reproducible) {
                out.emplace_back("/Brepro");
                out.emplace_back("/experimental:deterministic"); // cl ignores /pathmap without it
                for (const auto& map : s_.prefix_maps) {
                    // cl compares text: sources are passed with `/`, but it writes `\` itself.
                    out.push_back("/pathmap:" + map);
                    auto native = map;
                    std::ranges::replace(native.begin(), native.begin() + static_cast<std::ptrdiff_t>(map.rfind('=')),
                                         '/', '\\');
                    out.push_back("/pathmap:" + native);
                }
            }
            return out;
        }
        std::vector<std::string> out = target_option();
        const auto arch = arch_flags();
        out.insert(out.end(), arch.begin(), arch.end());
        if (s_.firmware.freestanding) {
            out.emplace_back("\x01"
                             "free"); // -ffreestanding, and for C++ no exceptions or RTTI (Compile::words())
        }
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
        if (p.coverage && p.coverage_all) {
            const auto coverage = coverage_flags();
            out.insert(out.end(), coverage.begin(), coverage.end());
        }
        if (p.fuzz) {
            out.emplace_back("-fsanitize=fuzzer-no-link"); // every package; fuzz targets link libFuzzer's main()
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

    /// Flags every link gets: `CMAKE_<LANG>_FLAGS`, the build type's, sanitizers, LTO, the build id,
    /// static linking, then `CMAKE_<EXE|SHARED>_LINKER_FLAGS`.
    [[nodiscard]] std::vector<std::string> global_link_flags(bool executable, Language language) const {
        if (s_.cmake_toolchain) {
            auto out = executable ? s_.cmake_toolchain->executable_link_flags : s_.cmake_toolchain->shared_link_flags;
            if (msvc() && !executable) {
                out.insert(out.begin(), "/dll"); // in CMake's link rule, so not among the flags it reports
            }
            return out;
        }
        if (msvc()) {
            // Never /INCREMENTAL, CMake's debug default (the generated CMake turns it off too): it goes by timestamps,
            // so after two quick builds a relinked program could keep a library's old code.
            // link.exe's: the build type's, the subsystem (or /dll), then CMAKE_<EXE|SHARED>_LINKER_FLAGS.
            std::vector<std::string> out = s_.profile.cmake_build_type() == "Release"
                                               ? std::vector<std::string>{"/INCREMENTAL:NO"}
                                               : std::vector<std::string>{"/debug", "/INCREMENTAL:NO"};
            out.emplace_back(executable ? "/subsystem:console" : "/dll");
            if (s_.profile.lto) {
                out.insert(out.end(), {"-INCREMENTAL:NO", "-LTCG"});
            }
            if (s_.profile.reproducible) {
                out.emplace_back("/Brepro");
            }
            const auto& linker_init = executable ? s_.target.exe_linker_flags_init : s_.target.shared_linker_flags_init;
            out.insert(out.end(), linker_init.begin(), linker_init.end());
            return out;
        }
        auto out = target_option();
        if (const auto init = s_.target.flags_init.find(language); init != s_.target.flags_init.end()) {
            out.insert(out.end(), init->second.begin(), init->second.end());
        }
        const auto type_flags = build_type_flags();
        out.insert(out.end(), type_flags.begin(), type_flags.end());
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
        if (p.coverage) {
            out.emplace_back(gcc() ? "--coverage" : "-fprofile-instr-generate"); // every program links the runtime
        }
        if (p.reproducible && !s_.apple) {
            out.emplace_back("-Wl,--build-id=sha1");
        }
        if (s_.sysroot) {
            out.push_back("--sysroot=" + s_.sysroot->generic_string());
        }
        if (executable && s_.firmware.freestanding) {
            out.emplace_back("-nostartfiles"); // the start-up code comes from the package or its board support package
        }
        if (executable && s_.static_link) {
            out.emplace_back("-static");
        }
        const auto& linker_init = executable ? s_.target.exe_linker_flags_init : s_.target.shared_linker_flags_init;
        out.insert(out.end(), linker_init.begin(), linker_init.end());
        return out;
    }

    /** Flags of one language's sources, marked for Compile::words(). */
    static void add_language_flags(std::vector<std::string>& out, const std::vector<std::string>& c,
                                   const std::vector<std::string>& cxx) {
        for (const auto& f : c) {
            out.push_back(std::string{kOnlyC} + f);
        }
        for (const auto& f : cxx) {
            out.push_back(std::string{kOnlyCxx} + f);
        }
    }

    /// The root's (members') profile settings: opt-level, debug info, defines and flags.
    void member_flags(std::vector<std::string>& flags, std::vector<std::string>& defines) const {
        const auto& p = s_.profile;
        if (p.overrides_opt_level()) {
            if (msvc()) {
                // cmake_gen's _cx_msvc_opt_<level>.
                const auto level = p.opt_level;
                flags.emplace_back(level == "0" ? "/Od" : level == "2" || level == "3" ? "/O2" : "/O1");
            } else {
                flags.push_back("-O" + p.opt_level);
            }
        }
        if (p.overrides_debug()) {
            if (msvc()) {
                if (p.debug) {
                    flags.emplace_back("/Zi");
                }
            } else {
                flags.emplace_back(p.debug ? "-g" : "-g0");
            }
        }
        for (const auto& d : p.defines) {
            defines.push_back(d);
        }
        flags.insert(flags.end(), p.flags.begin(), p.flags.end());
        add_language_flags(flags, p.c_flags, p.cxx_flags);
        if (p.coverage && !p.coverage_all) {
            const auto coverage = coverage_flags();
            flags.insert(flags.end(), coverage.begin(), coverage.end());
        }
        if (p.reproducible && !msvc()) {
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
            const auto compiler = kind == std_module::Kind::Gcc    ? std::optional{lints::Compiler::Gcc}
                                  : kind == std_module::Kind::Msvc ? std::optional{lints::Compiler::Msvc}
                                  : kind == std_module::Kind::Clang || kind == std_module::Kind::AppleClang
                                      ? std::optional{lints::Compiler::Clang}
                                      : std::nullopt;
            auto& flags = out[language];
            if (lints::is_default_set(spec)) {
                flags = kind == std_module::Kind::Msvc ? std::vector<std::string>{"/W4"}
                                                       : std::vector<std::string>{"-Wall", "-Wextra", "-Wpedantic"};
            } else if (compiler) {
                flags = lints::flags(spec, *compiler, language == Language::Cxx);
            }
            if (spec.deny_warnings || s_.deny_warnings) {
                flags.emplace_back(kind == std_module::Kind::Msvc ? "/WX" : "-Werror");
            }
        }
        return out;
    }

    static std::string standard_flag(Language language, int standard, bool msvc) {
        if (msvc) {
            // CMake's MSVC compile features: C++23 is -std:c++latest; C++11 and C99 need no option.
            if (language == Language::Cxx) {
                return standard >= 23 ? "-std:c++latest" : standard >= 14 ? std::format("-std:c++{}", standard) : "";
            }
            return standard >= 11 ? std::format("-std:c{}", standard) : "";
        }
        return language == Language::Cxx ? std::format("-std=c++{}", standard) : std::format("-std=gnu{}", standard);
    }

    /** Before a flag in Compile::flags: only for the C, or only for the C++ sources. */
    static constexpr std::string_view kOnlyC = "\x01"
                                               "only-c ";
    static constexpr std::string_view kOnlyCxx = "\x01"
                                                 "only-cxx ";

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
        /** `CMAKE_<LANG>_FLAGS_INIT`, where `flags` has the "\x01init" marker. */
        std::map<Language, std::vector<std::string>> init = {};
        /** The precompiled header the sources of its language use. */
        std::optional<Pch> pch = std::nullopt;
        /** Generated files that must exist before anything compiles: the package's and its dependencies'. */
        std::vector<path> order_only = {};
        /** cl's spelling: `-external:I` for system directories, `-std:c++latest`. */
        bool msvc = false;
        /** The whole command line of CUDA and HIP sources (no warnings, as with CMake). */
        std::map<build_model::Source::Kind, std::vector<std::string>> gpu = {};

        static const std::map<Language, std::vector<std::string>>& freestanding() {
            static const std::map<Language, std::vector<std::string>> flags{
                {Language::C, {"-ffreestanding"}}, {Language::Cxx, {"-ffreestanding", "-fno-exceptions", "-fno-rtti"}}};
            return flags;
        }

        static const std::map<Language, std::vector<std::string>>& no_flags() {
            static const std::map<Language, std::vector<std::string>> none;
            return none;
        }

        [[nodiscard]] std::vector<std::string> words(Language language) const {
            std::vector<std::string> out;
            for (const auto& d : defines) {
                out.push_back("-D" + d);
            }
            // CMake writes the user directories first, then the system ones, each in order.
            bool any_system = false;
            for (const auto& [dir, system] : includes) {
                if (!system) {
                    out.push_back("-I" + dir.generic_string());
                }
            }
            for (const auto& [dir, system] : includes) {
                if (system && msvc) {
                    out.push_back("-external:I" + dir.generic_string());
                } else if (system) {
                    out.insert(out.end(), {"-isystem", dir.generic_string()});
                }
                any_system = any_system || system;
            }
            if (any_system && msvc) {
                out.emplace_back("-external:W0"); // CMake's: no warnings from system headers
            }
            const auto append = [&](auto first, auto last) {
                for (auto it = first; it != last; ++it) {
                    const auto& by_language = *it == "\x01lints"  ? lints
                                              : *it == "\x01init" ? init
                                              : *it == "\x01"
                                                       "free"
                                                  ? freestanding()
                                                  : no_flags();
                    if (it->starts_with(kOnlyC) || it->starts_with(kOnlyCxx)) {
                        const auto only = language == Language::C ? kOnlyC : kOnlyCxx;
                        if (it->starts_with(only)) {
                            out.push_back(it->substr(only.size()));
                        }
                    } else if (!it->starts_with('\x01')) {
                        out.push_back(*it);
                    } else if (const auto l = by_language.find(language); l != by_language.end()) {
                        out.insert(out.end(), l->second.begin(), l->second.end());
                    }
                }
            };
            const auto split = std::ranges::find(flags, std::string{"\x01std"});
            append(flags.begin(), split);
            if (const auto it = standards.find(language); it != standards.end()) {
                if (auto flag = standard_flag(language, it->second, msvc); !flag.empty()) {
                    out.push_back(std::move(flag));
                }
            }
            if (split != flags.end()) {
                append(std::next(split), flags.end());
            }
            return out;
        }
    };

    /// What users of a plain CMake dependency get, as build_model::usage() takes it.
    [[nodiscard]] std::optional<build_model::Usage> external_usage(const std::string& package) const {
        const auto it = s_.external_packages.find(package);
        if (it == s_.external_packages.end()) {
            return std::nullopt;
        }
        return build_model::Usage{.defines = it->second.defines,
                                  .includes = it->second.includes,
                                  .standards = {},
                                  .import_std = false,
                                  .flags = it->second.flags};
    }

    /// The plain CMake dependencies' libraries, built by CMake. Ninja runs it every time and
    /// `restat` keeps what links them from relinking when nothing changed.
    void emit_cmake_build() {
        if (s_.cmake_build.empty()) {
            return;
        }
        std::vector<path> outputs;
        for (const auto& [name, used] : s_.external_packages) {
            for (const auto& lib : used.libraries) {
                const auto relative = lib.lexically_relative(s_.cmake_build_dir);
                if (!relative.empty() && relative.begin()->string() != ".." && !std::ranges::contains(outputs, lib)) {
                    outputs.push_back(lib);
                }
            }
        }
        line("# --- plain CMake dependencies");
        line("build cx_always_run: phony");
        line("build cx_cmake_dependencies{}: cmake_external | cx_always_run", paths(outputs));
        line("  cmd = {}", q(s_.cmake_build));
        line("");
    }

    /// A target's compile settings: its own Private and Public ones, then what its links give it
    /// (build_model::usage()), turned into GCC and Clang flags. Defines are sorted, as CMake writes them.
    Compile compile_settings(const PlannedTarget& t) {
        using build_model::Scope;
        const auto& s = t.settings;
        Compile c;
        c.id = t.id;
        const auto add_include = [&](const build_model::Include& inc) {
            const auto dir = resolve(inc);
            if (!std::ranges::contains(c.includes, dir, &std::pair<path, bool>::first)) {
                c.includes.emplace_back(dir, inc.system);
            }
        };
        if (s_.cmake_toolchain) {
            // The toolchain's directory-wide settings come before the target's.
            for (const auto& inc : s_.cmake_toolchain->includes) {
                add_include(inc);
            }
            c.defines.insert(c.defines.end(), s_.cmake_toolchain->defines.begin(), s_.cmake_toolchain->defines.end());
        }
        for (const auto& inc : s.includes) {
            if (inc.scope != Scope::Interface) {
                add_include(inc.value);
            }
        }
        for (const auto& d : s.defines) {
            if (d.scope != Scope::Interface) {
                c.defines.push_back(d.value);
            }
        }
        for (const auto& st : s.standards) {
            if (st.scope != Scope::Interface) {
                auto& year = c.standards[st.value.language];
                year = std::max(year, st.value.year);
            }
        }
        c.import_std = s.import_std && *s.import_std != Scope::Interface;
        bool uses_external = false;
        const auto used = build_model::usage(plan_, t, [&](const std::string& package) {
            auto given = external_usage(package);
            uses_external = uses_external || given.has_value();
            return given;
        });
        // Headers of dependencies built by CMake (configure and SCons projects install theirs)
        // exist only once their step ran.
        if (uses_external && !s_.cmake_build.empty()) {
            c.order_only.emplace_back("cx_cmake_dependencies");
        }
        for (const auto& inc : used.includes) {
            add_include(inc);
        }
        c.defines.insert(c.defines.end(), used.defines.begin(), used.defines.end());
        for (const auto& [language, year] : used.standards) {
            auto& mine = c.standards[language];
            mine = std::max(mine, year);
        }
        c.import_std = c.import_std || used.import_std;
        // <FLAGS>: CMAKE_<LANG>_FLAGS, the build type's, then the standard (after the marker), then the options.
        c.msvc = msvc();
        c.init = init_flags();
        c.flags = {"\x01init"};
        const auto type_flags = build_type_flags();
        c.flags.insert(c.flags.end(), type_flags.begin(), type_flags.end());
        c.flags.emplace_back("\x01std");
        if (msvc() && !s_.cmake_toolchain) {
            const auto abstraction = msvc_abstraction_flags();
            c.flags.insert(c.flags.end(), abstraction.begin(), abstraction.end());
        }
        const auto global = global_compile_flags();
        c.flags.insert(c.flags.end(), global.begin(), global.end());
        // Freestanding code gets none: it would need a global offset table, which most linker scripts for
        // boards don't copy to RAM.
        const bool pic = s.position_independent && !s_.firmware.freestanding;
        if (pic && !msvc()) {
            c.flags.emplace_back("-fPIC");
        }
        if (s.hidden_visibility && !msvc()) {
            c.flags.emplace_back("-fvisibility=hidden");
            if (t.language == Language::Cxx) {
                c.flags.emplace_back("-fvisibility-inlines-hidden");
            }
        }
        for (const auto& f : s.flags) {
            if (f.scope != Scope::Interface) {
                c.flags.push_back(f.value);
            }
        }
        const auto own = [](const std::vector<build_model::Scoped<std::string>>& scoped) {
            std::vector<std::string> out;
            for (const auto& f : scoped) {
                if (f.scope != Scope::Interface) {
                    out.push_back(f.value);
                }
            }
            return out;
        };
        add_language_flags(c.flags, own(s.c_flags), own(s.cxx_flags));
        c.flags.insert(c.flags.end(), used.flags.begin(), used.flags.end());
        add_language_flags(c.flags, used.c_flags, used.cxx_flags);
        if (s.warnings != build_model::Warnings::Off) {
            c.flags.emplace_back("\x01lints");
            c.lints = lint_flags(s.lints);
        }
        if (t.profile_settings) {
            member_flags(c.flags, c.defines);
        }
        std::ranges::sort(c.defines);
        const auto [first, last] = std::ranges::unique(c.defines);
        c.defines.erase(first, last);
        if (c.import_std) {
            auto& standard = c.standards[Language::Cxx];
            standard = std::max(standard, s_.std_standard);
        }
        if (t.reuse_pch_from) {
            // The static library's precompiled header serves its programs too, with its -fPIC.
            if (const auto pch = pchs_.find(*t.reuse_pch_from); pch != pchs_.end()) {
                if (!msvc() && !s_.firmware.freestanding) {
                    c.flags.emplace_back("-fPIC");
                }
                c.pch = pch->second;
            }
        }
        // CUDA and HIP sources: the target's defines and directories, then the GPU compiler's
        // flags as CMake found them, the GPU standard, and the options that apply to every language.
        for (const auto& [kind, language, standard] :
             {std::tuple{build_model::Source::Kind::Cuda, "CUDA", s.cuda_standard},
              std::tuple{build_model::Source::Kind::Hip, "HIP", s.hip_standard}}) {
            const auto tool = s_.gpu.find(language);
            if (!standard || tool == s_.gpu.end()) {
                continue;
            }
            Compile plain = c;
            plain.flags.clear();
            plain.standards.clear();
            auto words = plain.words(Language::Cxx);
            words.insert(words.end(), tool->second.flags.begin(), tool->second.flags.end());
            words.push_back(std::format("-std=c++{}", *standard));
            const bool nvcc = tool->second.id == "NVIDIA";
            if (pic) {
                words.emplace_back(nvcc ? "-Xcompiler=-fPIC" : "-fPIC");
            }
            for (const auto& f : s.flags) {
                if (f.scope != Scope::Interface) {
                    words.push_back(f.value);
                }
            }
            words.insert(words.end(), used.flags.begin(), used.flags.end());
            if (t.profile_settings) {
                const auto& p = s_.profile;
                if (p.overrides_opt_level()) {
                    words.push_back("-O" + p.opt_level);
                }
                if (p.overrides_debug() && p.debug) {
                    words.emplace_back("-g");
                }
                words.insert(words.end(), p.flags.begin(), p.flags.end());
            }
            c.gpu[kind] = std::move(words);
        }
        // What the target's and its links' generators write comes first.
        const auto add_generated = [&](const std::string& package) {
            if (const auto it = generated_by_.find(package); it != generated_by_.end()) {
                for (const auto& file : it->second) {
                    if (!std::ranges::contains(c.order_only, file)) {
                        c.order_only.push_back(file);
                    }
                }
            }
        };
        for (const auto& id : build_model::link_closure(plan_, t)) {
            if (const auto linked = plan_.find(id)) {
                add_generated(linked->get().package);
            }
        }
        add_generated(t.package);
        return c;
    }

    /// One object: its build statement and its compile_commands.json entry.
    Result<path> emit_object(const PlannedTarget& t, const Compile& c, const path& source) {
        const auto inside = [](const path& file, const path& dir) {
            auto r = file.lexically_relative(dir);
            return r.empty() || r.begin()->string() == ".." ? path{} : r;
        };
        // Unity sources live in the build tree; everything else below its package, else by absolute path.
        auto relative = inside(source, s_.build_dir);
        if (relative.empty()) {
            relative = inside(source, t.root);
        }
        if (relative.empty()) {
            relative = path{"abs"} / source.relative_path();
        }
        const auto object = path{"obj"} / (c.id + ".dir") / (relative.generic_string() + object_suffix());
        if (const auto gpu = std::ranges::find(t.sources, source, &build_model::Source::file);
            gpu != t.sources.end() && c.gpu.contains(gpu->kind)) {
            return emit_gpu_object(c, source, object, gpu->kind);
        }
        const bool c_lang = is_c_source(source);
        const auto language = c_lang ? Language::C : Language::Cxx;
        auto words = c.words(language);
        if (dyndep_ && !c_lang) {
            if (const auto standard = c.standards.find(Language::Cxx);
                standard != c.standards.end() && standard->second >= 20) {
                return emit_scanned_object(t, c, source, object, std::move(words));
            }
        }
        const auto info = scans_.find(source);
        const bool provides = info != scans_.end() && info->second.provides.has_value();
        std::vector<path> implicit;
        std::optional<path> bmi;
        bool modules = false;
        if (!c_lang) {
            auto closure = import_closure(t, source);
            if (!closure) {
                return forward_error(closure);
            }
            modules = provides || !closure->empty();
            for (const auto& name : *closure) {
                const auto provider = provider_for(name, t); // import_closure() found every one
                if (!provider) {
                    continue;
                }
                const auto& file = provider->get().bmi;
                implicit.push_back(file);
                if (msvc()) {
                    words.insert(words.end(), {"/reference", std::format("{}={}", name, file.generic_string())});
                } else if (!gcc()) {
                    words.push_back(std::format("-fmodule-file={}={}", name, file.generic_string()));
                }
            }
            if (modules && gcc()) {
                // -fdeps-format keeps the module rules out of the depfile, which Ninja couldn't read.
                words.emplace_back("-fmodules-ts");
                words.push_back("-fmodule-mapper=" + gcc_mapper_for(t).generic_string());
                words.emplace_back("-fdeps-format=p1689r5");
            }
            if (provides) {
                if (const auto own = provider_for(*info->second.provides, t)) {
                    bmi = own->get().bmi;
                }
            }
        }
        // Module units never use precompiled headers (SKIP_PRECOMPILE_HEADERS, as with CMake).
        if (c.pch && c.pch->language == language && !is_module_unit(t, source)) {
            words.insert(words.end(), c.pch->words.begin(), c.pch->words.end());
            implicit.insert(implicit.end(), c.pch->files.begin(), c.pch->files.end());
        }
        if (s_.profile.reproducible && gcc()) {
            words.push_back("-frandom-seed=" + object.generic_string());
        }
        const auto pdb = pch_pdb(c, language, is_module_unit(t, source)).value_or(pdb_of(object));
        const auto rule = c_lang ? "cc" : provides ? "cxx_module" : "cxx";
        line("build {}{}: {} {}{}{}", ninja_path(object), bmi ? " | " + ninja_path(*bmi) : std::string{}, rule,
             ninja_path(source), implicit.empty() ? std::string{} : " |" + paths(implicit),
             c.order_only.empty() ? std::string{} : " ||" + paths(c.order_only));
        line("  flags = {}", q(words));
        if (msvc()) {
            line("  pdb = {}", escape_value(pdb.generic_string()));
        }
        if (bmi) {
            line("  bmi = {}", escape_value(bmi->generic_string()));
        }
        if (modules) {
            line("  run_cxx = $cxx");
        }
        // compile_commands.json: the command as the compiler sees it, without the launcher.
        json::Array args;
        args.emplace_back(c_lang ? s_.cc->program.string() : s_.cxx.program.string());
        for (const auto& w : words) {
            args.emplace_back(w);
        }
        if (msvc()) {
            // cl's rule: `/nologo /TP <words>`, as CMake writes it.
            args.insert(args.begin() + 1, json::Value{c_lang ? "/TC" : "/TP"});
            args.insert(args.begin() + 1, json::Value{"/nologo"});
            if (provides) {
                for (const auto& w : {std::string{"/interface"}, std::string{"/ifcOutput"}, bmi->generic_string()}) {
                    args.emplace_back(w);
                }
            }
            for (const auto& w : {"/Fo" + object.generic_string(), "/Fd" + pdb.generic_string(),
                                  std::string{"/FS"}, std::string{"-c"}}) {
                args.emplace_back(w);
            }
        } else {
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

    /// A CUDA or HIP object, with the GPU compiler CMake found.
    path emit_gpu_object(const Compile& c, const path& source, const path& object, build_model::Source::Kind kind) {
        const bool cuda = kind == build_model::Source::Kind::Cuda;
        const auto& words = c.gpu.find(kind)->second;
        line("build {}: {} {}{}", ninja_path(object), cuda ? "cuda" : "hip", ninja_path(source),
             c.order_only.empty() ? std::string{} : " ||" + paths(c.order_only));
        line("  flags = {}", q(words));
        const auto& tool = s_.gpu.find(cuda ? "CUDA" : "HIP")->second;
        json::Array args;
        args.emplace_back(tool.compiler.string());
        if (cuda && tool.id == "NVIDIA") {
            args.emplace_back("-forward-unknown-to-host-compiler");
        }
        for (const auto& w : words) {
            args.emplace_back(w);
        }
        for (const auto& w : {std::string{"-x"}, std::string{cuda ? (tool.id == "NVIDIA" ? "cu" : "cuda") : "hip"},
                              std::string{"-c"}, source.generic_string(), std::string{"-o"}, object.generic_string()}) {
            args.emplace_back(w);
        }
        json::Value entry{json::Object{}};
        entry.set("directory", s_.build_dir.generic_string());
        entry.set("arguments", std::move(args));
        entry.set("file", source.generic_string());
        entry.set("output", object.generic_string());
        commands_.push_back(std::move(entry));
        return object;
    }

    /// A C++20 object in P1689 mode: a scan, then a compile whose module edges and map come from
    /// the collated dyndep file.
    Result<path> emit_scanned_object(const PlannedTarget& t, const Compile& c, const path& source, const path& object,
                                     std::vector<std::string> words) {
        const auto ddi = path{object.generic_string() + ".ddi"};
        const auto modmap = path{object.generic_string() + ".modmap"};
        const bool unit = is_module_unit(t, source);
        std::vector<path> implicit{modmap};
        if (c.pch && c.pch->language == Language::Cxx && !unit) {
            words.insert(words.end(), c.pch->words.begin(), c.pch->words.end());
            implicit.insert(implicit.end(), c.pch->files.begin(), c.pch->files.end());
        }
        if (s_.profile.reproducible && gcc()) {
            words.push_back("-frandom-seed=" + object.generic_string());
        }
        const auto order_only = c.order_only.empty() ? std::string{} : " ||" + paths(c.order_only);
        line("build {}: scan_cxx {}{}", ninja_path(ddi), ninja_path(source), order_only);
        line("  flags = {}", q(words));
        line("  obj = {}", escape_value(object.generic_string()));
        std::vector<std::string> x;
        if (msvc()) {
            words.push_back("@" + modmap.generic_string());
            if (unit) {
                x = {"/interface"};
            }
        } else if (gcc()) {
            words.insert(words.end(),
                         {"-fmodules-ts", "-fmodule-mapper=" + modmap.generic_string(), "-fdeps-format=p1689r5"});
            x = {"-x", "c++"};
        } else {
            words.push_back("@" + modmap.generic_string());
            if (unit) {
                x = {"-x", "c++-module"};
            }
        }
        line("build {}: cxx_dyndep {} |{} || {}{}", ninja_path(object), ninja_path(source), paths(implicit),
             kDyndepFile, c.order_only.empty() ? std::string{} : paths(c.order_only));
        line("  flags = {}", q(words));
        line("  x = {}", q(x));
        const auto pdb = pch_pdb(c, Language::Cxx, unit);
        if (msvc()) {
            line("  pdb = {}", escape_value(pdb.value_or(pdb_of(object)).generic_string()));
        }
        line("  dyndep = {}", kDyndepFile);
        auto all = words;
        all.insert(all.end(), x.begin(), x.end());
        add_command(false, all, object, source, pdb);
        ddi_files_.push_back(ddi);
        modmaps_.push_back(modmap);
        if (unit) {
            module_objects_.push_back(object);
        }
        return object;
    }

    /// `[build] precompiled-headers` of one target, as CMake builds them: `cmake_pch.hxx` (C: `.h`)
    /// in the target's directory, compiled with the target's flags, for the package's language only.
    Pch emit_pch(const PlannedTarget& t, const Compile& c) {
        const bool c_lang = t.language == Language::C;
        const auto dir = target_dir(c.id);
        const auto header = dir / (c_lang ? "cmake_pch.h" : "cmake_pch.hxx");
        const auto source = dir / (c_lang ? "cmake_pch.h.c" : "cmake_pch.hxx.cxx");
        const auto compiled = msvc() ? dir / "cmake_pch.pch" : path{header.string() + (gcc() ? ".gch" : ".pch")};
        // CMake's prologue: GCC's and Clang's system-header pragma, nothing for MSVC.
        std::string text =
            msvc() ? std::string{"/* generated by CMake */\n\n"}
                   : std::format("/* generated by CMake */\n\n#pragma {} system_header\n", gcc() ? "GCC" : "clang");
        if (!c_lang) {
            text += "#ifdef __cplusplus\n";
        }
        for (const auto& h : t.precompiled_headers) {
            const bool angle = h.starts_with('<') && h.ends_with('>');
            text += std::format("#include {}\n",
                                angle ? h : "\"" + (t.root / h).lexically_normal().generic_string() + "\"");
        }
        if (!c_lang) {
            text += "#endif // __cplusplus\n";
        }
        output_.files.emplace_back(header, std::move(text));
        output_.files.emplace_back(source, "/* generated by CMake */\n");
        const auto language = c_lang ? Language::C : Language::Cxx;
        auto words = c.words(language);
        if (msvc()) {
            // `/Yc` writes the PCH and an object the target links; users read it with `/Yu`.
            const auto object = path{source.string() + ".obj"};
            const auto h = header.generic_string();
            const auto fp = "/Fp" + compiled.generic_string();
            const auto pdb = pdb_of(object);
            words.insert(words.end(), {"/Yc" + h, fp, "/FI" + h});
            line("build {} | {}: {} {} | {}{}", ninja_path(object), ninja_path(compiled), c_lang ? "cc" : "cxx",
                 ninja_path(source), ninja_path(header),
                 c.order_only.empty() ? std::string{} : " ||" + paths(c.order_only));
            line("  flags = {}", q(words));
            line("  pdb = {}", escape_value(pdb.generic_string()));
            add_command(c_lang, words, object, source, pdb);
            return Pch{.language = language,
                       .words = {"/Yu" + h, fp, "/FI" + h},
                       .files = {header, compiled},
                       .object = object,
                       .pdb = pdb};
        }
        words.emplace_back("-Winvalid-pch");
        const std::string kind = c_lang ? "c-header" : "c++-header";
        if (gcc()) {
            words.insert(words.end(), {"-x", kind, "-include", header.generic_string()});
        } else {
            // CMake adds -fpch-instantiate-templates for Clang only, never AppleClang.
            if (s_.cxx.kind == std_module::Kind::Clang) {
                words.emplace_back("-fpch-instantiate-templates");
            }
            words.insert(words.end(), {"-Xclang", "-emit-pch", "-Xclang", "-include", "-Xclang",
                                       header.generic_string(), "-x", kind});
        }
        line("build {}: {} {} | {}{}", ninja_path(compiled), c_lang ? "cc" : "cxx", ninja_path(source),
             ninja_path(header), c.order_only.empty() ? std::string{} : " ||" + paths(c.order_only));
        line("  flags = {}", q(words));
        add_command(c_lang, words, compiled, source);
        Pch pch{.language = language, .words = {"-Winvalid-pch"}, .files = {header, compiled}};
        if (gcc()) {
            pch.words.insert(pch.words.end(), {"-include", header.generic_string()});
        } else {
            pch.words.insert(pch.words.end(), {"-Xclang", "-include-pch", "-Xclang", compiled.generic_string(),
                                               "-Xclang", "-include", "-Xclang", header.generic_string()});
        }
        return pch;
    }

    /// A unity build's sources, as CMake writes them: per language, `unity-batch-size` sources
    /// (CMake's default: 8) per `Unity/unity_<n>_<c|cxx>.<c|cxx>`; module units compile alone.
    std::vector<path> unity_sources(const PlannedTarget& t, const std::string& id, const std::vector<path>& sources) {
        const auto batch = s_.profile.unity_batch_size > 0 ? static_cast<std::size_t>(s_.profile.unity_batch_size) : 8;
        std::vector<path> out;
        std::vector<path> alone;
        std::map<std::string, std::vector<path>> by_language;
        for (const auto& src : sources) {
            const auto source = std::ranges::find(t.sources, src, &build_model::Source::file);
            const bool gpu = source != t.sources.end() && (source->kind == build_model::Source::Kind::Cuda ||
                                                           source->kind == build_model::Source::Kind::Hip);
            if (is_module_unit(t, src) || gpu) {
                alone.push_back(src);
            } else {
                by_language[is_c_source(src) ? "c" : "cxx"].push_back(src);
            }
        }
        for (const auto& [language, files] : by_language) {
            for (std::size_t first = 0, n = 0; first < files.size(); first += batch, ++n) {
                std::string text = "/* generated by CMake */\n\n";
                for (std::size_t i = first; i < std::min(files.size(), first + batch); ++i) {
                    text += std::format("/* NOLINTNEXTLINE(bugprone-suspicious-include,misc-include-cleaner) */\n"
                                        "#include \"{}\"\n\n",
                                        files[i].generic_string());
                }
                const auto file = target_dir(id) / "Unity" / std::format("unity_{}_{}.{}", n, language, language);
                output_.files.emplace_back(file, std::move(text));
                out.push_back(file);
            }
        }
        out.insert(out.end(), alone.begin(), alone.end());
        return out;
    }

    /// The objects of one target: its sources, or their unity sources, with its precompiled header.
    Result<std::vector<path>> emit_target_objects(const PlannedTarget& t, Compile& c) {
        if (!c.pch && !t.precompiled_headers.empty()) {
            c.pch = emit_pch(t, c);
            pchs_.emplace(t.id, *c.pch);
        }
        std::vector<path> sources;
        for (const auto& src : t.sources) {
            sources.push_back(src.file);
        }
        auto objects = emit_objects(t, c, t.unity ? unity_sources(t, c.id, sources) : sources);
        // MSVC: whatever uses the header links its object, also when a library's header is reused.
        if (objects && c.pch && c.pch->object) {
            objects->push_back(*c.pch->object);
        }
        return objects;
    }

    /// The program database of a source's precompiled header, when it uses one.
    [[nodiscard]] static std::optional<path> pch_pdb(const Compile& c, Language language, bool module_unit) {
        return c.pch && c.pch->language == language && !module_unit ? c.pch->pdb : std::nullopt;
    }

    /// The program database (`/Fd`) of an object that uses no precompiled header.
    [[nodiscard]] static path pdb_of(const path& object) { return path{object.generic_string() + ".pdb"}; }

    void add_command(bool c_lang, const std::vector<std::string>& words, const path& output, const path& source,
                     const std::optional<path>& pdb = std::nullopt) {
        // compile_commands.json: the command as the compiler sees it, without the launcher.
        json::Array args;
        args.emplace_back(c_lang ? s_.cc->program.string() : s_.cxx.program.string());
        if (msvc()) {
            args.emplace_back("/nologo");
            args.emplace_back(c_lang ? "/TC" : "/TP");
        }
        for (const auto& w : words) {
            args.emplace_back(w);
        }
        if (msvc()) {
            for (const auto& w : {"/Fo" + output.generic_string(), "/Fd" + pdb.value_or(pdb_of(output)).generic_string(),
                                  std::string{"/FS"}, std::string{"-c"}, source.generic_string()}) {
                args.emplace_back(w);
            }
        } else {
            for (const auto& w :
                 {std::string{"-o"}, output.generic_string(), std::string{"-c"}, source.generic_string()}) {
                args.emplace_back(w);
            }
        }
        json::Value entry{json::Object{}};
        entry.set("directory", s_.build_dir.generic_string());
        entry.set("arguments", std::move(args));
        entry.set("file", source.generic_string());
        entry.set("output", output.generic_string());
        commands_.push_back(std::move(entry));
    }

    Result<std::vector<path>> emit_objects(const PlannedTarget& t, const Compile& c, const std::vector<path>& sources) {
        std::vector<path> out;
        for (const auto& src : sources) {
            auto object = emit_object(t, c, src);
            if (!object) {
                return forward_error(object);
            }
            out.push_back(std::move(*object));
        }
        return out;
    }

    [[nodiscard]] std::string library_file(std::string_view package, bool shared) const {
        const auto id = to_identifier(package);
        if (s_.windows) {
            // A DLL's import library is <id>.lib, so `kind = "both"` names its static one <id>_static.lib.
            if (shared) {
                return id + ".dll";
            }
            return id + (plan_.find(library_target(package) + "_shared") ? "_static.lib" : ".lib");
        }
        if (!shared) {
            return "lib" + id + ".a";
        }
        return "lib" + id + (s_.apple ? ".dylib" : ".so");
    }

    /// The link line after the objects: the libraries of the link closure, then `link-libraries`
    /// and link options of the target and everything it links.
    void link_inputs(const PlannedTarget& self, std::vector<path>& inputs, std::vector<std::string>& options,
                     std::vector<std::string>& libs, std::vector<path>& order_only) const {
        const auto add_settings = [&](const PlannedTarget& t) {
            for (const auto& f : t.settings.link_options) {
                add_unique(options, f.value);
            }
            for (const auto& link : t.settings.links) {
                if (link.value.kind != build_model::Link::Kind::Library) {
                    continue;
                }
                const auto& lib = link.value.name;
                const bool is_path = lib.find('/') != std::string::npos || lib.find('\\') != std::string::npos;
                const auto item = lib.starts_with('-') || lib.starts_with('/') || is_path ? lib
                                  : msvc()                                                ? lib + ".lib"
                                                                                          : "-l" + lib;
                if (!std::ranges::contains(libs, item)) {
                    libs.push_back(item);
                }
            }
        };
        add_settings(self);
        bool uses_std = self.settings.import_std.has_value();
        // Plain CMake dependencies of the target and of every library it links.
        std::vector<std::string> packages;
        const auto add_packages = [&](const PlannedTarget& t) {
            for (const auto& link : t.settings.links) {
                if (link.value.kind == build_model::Link::Kind::Package) {
                    add_unique(packages, link.value.name);
                }
            }
        };
        add_packages(self);
        for (const auto& id : build_model::link_closure(plan_, self)) {
            const auto t = plan_.find(id);
            if (!t) {
                continue;
            }
            if (const auto file = files_.find(id); file != files_.end()) {
                inputs.push_back(file->second);
            }
            if (const auto store = stores_.find(id); store != stores_.end()) {
                order_only.push_back(store->second); // stored as soon as something uses it
            }
            add_settings(t->get());
            add_packages(t->get());
            uses_std = uses_std || t->get().settings.import_std.has_value();
        }
        std::vector<path> external_libraries;
        // Whole items: two packages' `-framework A` and `-framework B` both keep their `-framework`.
        auto items = cmake_external::link_items(libs);
        for (const auto& package : packages) {
            const auto it = s_.external_packages.find(package);
            if (it == s_.external_packages.end()) {
                continue;
            }
            append_link_order(external_libraries, it->second.libraries);
            std::vector<std::vector<std::string>> package_items;
            for (const auto& item : cmake_external::link_items(it->second.link_items)) {
                add_unique(package_items, item);
            }
            append_link_order(items, package_items);
            if (!s_.cmake_build.empty()) {
                add_unique(order_only, path{"cx_cmake_dependencies"});
            }
        }
        inputs.insert(inputs.end(), external_libraries.begin(), external_libraries.end());
        libs.clear();
        for (const auto& item : items) {
            libs.insert(libs.end(), item.begin(), item.end());
        }
        if (uses_std && s_.std_module) {
            for (const auto& object : s_.std_module->objects) {
                inputs.push_back(object);
            }
        }
        if (msvc()) {
            // CMAKE_<LANG>_STANDARD_LIBRARIES with MSVC.
            for (const auto* lib : {"kernel32.lib", "user32.lib", "gdi32.lib", "winspool.lib", "shell32.lib",
                                    "ole32.lib", "oleaut32.lib", "uuid.lib", "comdlg32.lib", "advapi32.lib"}) {
                add_unique(libs, std::string{lib});
            }
        }
    }

    [[nodiscard]] std::string linker(const PlannedTarget& t) const {
        return q({t.link_language == Language::Cxx || !s_.cc ? s_.cxx.program.string() : s_.cc->program.string()});
    }

    Result<void> emit_target(const PlannedTarget& t) {
        // Fuzz targets only exist in fuzz builds; a cross build's tools are the host build's.
        if (t.skipped || (t.role == build_model::Role::Fuzz && !s_.profile.fuzz) ||
            (t.role == build_model::Role::Tool && !s_.host_tools.empty())) {
            line("# --- {}: skipped{}", t.id, t.skipped ? ", " + *t.skipped : std::string{});
            line("");
            return {};
        }
        line("# --- {} ({}{})", t.id, t.package, t.member ? ", member" : "");
        Result<void> emitted;
        switch (t.kind) {
        case build_model::TargetKind::InterfaceLibrary: break;
        case build_model::TargetKind::StaticLibrary:
        case build_model::TargetKind::SharedLibrary: emitted = emit_library(t); break;
        case build_model::TargetKind::Executable: emitted = emit_executable(t); break;
        }
        line("");
        return emitted;
    }

    /// A dependency's artifact-cache entry: `<cache>/artifacts/<name>-<key>`, keyed by the plan's
    /// identity and toolchain_identity(); nullopt when the cache is off or the package is never cached.
    std::optional<path> artifact_dir(const PlannedTarget& t) {
        if (!s_.artifact_cache || t.member || t.kind != build_model::TargetKind::StaticLibrary) {
            return std::nullopt;
        }
        const auto identity = plan_.identities.find(t.package);
        if (identity == plan_.identities.end() || !identity->second) {
            return std::nullopt;
        }
        std::string text = *identity->second + ";" + toolchain_identity(s_);
        if (t.settings.import_std) {
            text += ";" + (s_.std_module ? s_.std_module->identity : std::string{});
        }
        auto dir = *s_.artifact_cache / (package_file_name(t.package) + "-" + sha256_hex(text));
        add_unique(artifact_dirs_, dir);
        return dir;
    }

    Result<void> emit_library(const PlannedTarget& t) {
        if (!t.export_header.empty()) {
            // Every compiled library gets <name>/export.h(pp), as with CMake.
            output_.files.emplace_back(export_dir(t.package) / t.export_header,
                                       export_header(to_identifier(t.package), t.export_symbol, msvc()));
        }
        const auto cached = artifact_dir(t);
        if (cached && fs::exists(*cached / "cx-artifact.ok")) {
            // Built before with the same inputs and toolchain: reuse it.
            cache::touch(*cached);
            (void)fs::write_file(*cached / "cx-artifact.used", ""); // what `cx cache gc` reads, as CMake touches it
            if (term::verbose()) {
                term::note(std::format("`{}` comes from the artifact cache ({})", t.package, cached->string()));
            }
            const auto file = *cached / "library.a";
            line("build {}: phony {}", t.id, ninja_path(file));
            files_.emplace(t.id, file);
            return {};
        }
        auto c = compile_settings(t);
        auto objects = emit_target_objects(t, c);
        if (!objects) {
            return forward_error(objects);
        }
        if (t.kind == build_model::TargetKind::StaticLibrary) {
            const auto file = (t.member ? s_.output_dir : s_.build_dir / "deps") / library_file(t.package, false);
            line("build {}: archive{}", ninja_path(file), paths(*objects));
            line("  arflags = {}", msvc()                                 ? q(msvc_archive_flags())
                                   : s_.profile.reproducible && !s_.apple ? "qcsD"
                                                                          : "qcs");
            line("build {}: phony {}", t.id, ninja_path(file));
            files_.emplace(t.id, file);
            if (t.group == build_model::Group::Default) {
                defaults_.push_back(file);
            }
            if (cached && !t.export_header.empty()) {
                const auto marker = *cached / "cx-artifact.ok";
                const auto header = export_dir(t.package) / t.export_header;
                line("build {}: store_artifact {} {}", ninja_path(marker), ninja_path(file), ninja_path(header));
                line("  dir = {}", q({cached->generic_string()}));
                line("  name = {}", q({t.package}));
                line("  lib = {}", q({file.generic_string()}));
                line("  header = {}", q({header.generic_string()}));
                stores_.emplace(t.id, marker);
            }
            return {};
        }
        const auto file = s_.output_dir / library_file(t.package, true);
        std::vector<path> inputs = *objects;
        std::vector<std::string> options;
        std::vector<std::string> libs;
        std::vector<path> stored;
        link_inputs(t, inputs, options, libs, stored);
        auto flags = global_link_flags(false, t.link_language);
        flags.insert(flags.end(), options.begin(), options.end());
        if (t.profile_settings) {
            const auto profile = profile_link_flags();
            flags.insert(flags.end(), profile.begin(), profile.end());
        }
        // Users link a DLL through its import library.
        std::optional<path> import_lib;
        if (s_.windows) {
            import_lib = s_.output_dir / (to_identifier(t.package) + ".lib");
            flags.push_back("/implib:" + import_lib->generic_string());
        } else if (s_.apple) {
            flags.insert(flags.end(), {"-dynamiclib", "-install_name", "@rpath/" + library_file(t.package, true)});
        } else {
            flags.insert(flags.end(), {"-shared", "-Wl,-soname," + library_file(t.package, true)});
        }
        line("build {}{}: link{}{}", ninja_path(file), import_lib ? " | " + ninja_path(*import_lib) : std::string{},
             paths(inputs), stored.empty() ? std::string{} : " ||" + paths(stored));
        line("  linker = {}", linker(t));
        line("  ldflags = {}", q(flags));
        line("  libs = {}", q(libs));
        line("  what = CXX shared library");
        line("build {}: phony {}", t.id, ninja_path(file));
        files_.emplace(t.id, import_lib.value_or(file));
        dlls_.emplace(t.id, file);
        defaults_.push_back(file);
        // Installed as CMake installs it: a DLL with the programs, a shared object in lib/.
        install_ += std::format("bin\t{}\t{}\n", file.generic_string(), s_.windows ? "bin" : "lib");
        return {};
    }

    /// The profile's link flags for members, and with MSVC `/DEBUG` when it asks for debug information.
    [[nodiscard]] std::vector<std::string> profile_link_flags() const {
        auto out = s_.profile.link_flags;
        if (msvc() && s_.profile.overrides_debug() && s_.profile.debug) {
            out.insert(out.begin(), "/DEBUG");
        }
        return out;
    }

    Result<void> emit_executable(const PlannedTarget& t) {
        using build_model::Role;
        auto c = compile_settings(t);
        auto objects = emit_target_objects(t, c);
        if (!objects) {
            return forward_error(objects);
        }
        const std::string suffix = s_.cmake_toolchain ? s_.cmake_toolchain->executable_suffix
                                   : s_.windows       ? ".exe"
                                                      : "";
        const std::string exe = t.name + suffix;
        const auto file = t.role == Role::Test      ? s_.build_dir / (t.id + suffix)
                          : t.role == Role::Tool    ? s_.build_dir / kToolsDir / t.package / exe
                          : t.output_subdir.empty() ? s_.output_dir / exe
                                                    : s_.output_dir / t.output_subdir / exe;
        std::vector<path> inputs = *objects;
        std::vector<std::string> options;
        std::vector<std::string> libs;
        std::vector<path> stored;
        link_inputs(t, inputs, options, libs, stored);
        auto flags = global_link_flags(true, t.link_language);
        flags.insert(flags.end(), options.begin(), options.end());
        if (t.profile_settings) {
            const auto profile = profile_link_flags();
            flags.insert(flags.end(), profile.begin(), profile.end());
        }
        if (s_.windows && t.role != Role::Test) {
            // No RPATH on Windows: the DLLs a program links are copied next to it (CMake's
            // $<TARGET_RUNTIME_DLLS>); tests find them through PATH instead.
            for (const auto& id : build_model::link_closure(plan_, t)) {
                const auto dll = dlls_.find(id);
                if (dll == dlls_.end() || dll->second.parent_path() == file.parent_path()) {
                    continue;
                }
                const auto copy = file.parent_path() / dll->second.filename();
                line("build {}: copy_file {}", ninja_path(copy), ninja_path(dll->second));
                stored.push_back(copy);
            }
        }
        // `[[resource]]`: copied next to the program, which never relinks for them.
        for (const auto& r : t.program_resources) {
            const auto destination = (file.parent_path() / r.destination).lexically_normal();
            const auto [it, added] = copied_.try_emplace(destination, r.source, r.package);
            if (!added && it->second.first != r.source) {
                return fail("`[[resource]]` of `{}` and of `{}` both put a file at `{}` next to the programs (`{}` and "
                            "`{}`); change one entry's `to`",
                            it->second.second, r.package, r.destination, it->second.first.generic_string(),
                            r.source.generic_string());
            }
            if (added) {
                line("build {}: copy_file {}", ninja_path(destination), ninja_path(r.source));
            }
            stored.push_back(destination);
        }
        if (t.role == Role::Fuzz) {
            flags.emplace_back("-fsanitize=fuzzer");
        }
        std::vector<path> link_depends;
        if (s_.firmware.linker_script && t.member && t.role != Role::Tool) {
            flags.push_back("-T" + s_.firmware.linker_script->generic_string());
            link_depends.push_back(*s_.firmware.linker_script); // relinked when the script changes
        }
        if (t.rpath_origin && !s_.windows) {
            // The package's shared library next to the program, and in ../lib once installed.
            const std::string origin = s_.apple ? "@loader_path" : "$ORIGIN";
            const auto here = t.output_subdir.empty() || t.role == Role::Test ? origin : origin + "/..";
            if (t.role == Role::Test) {
                flags.push_back("-Wl,-rpath," + s_.output_dir.generic_string());
            } else {
                flags.push_back(std::format("-Wl,-rpath,{}", here));
                flags.push_back(std::format("-Wl,-rpath,{}/../lib", origin));
            }
        }
        line("build {}: link{}{}{}", ninja_path(file), paths(inputs),
             link_depends.empty() ? std::string{} : " |" + paths(link_depends),
             stored.empty() ? std::string{} : " ||" + paths(stored));
        line("  linker = {}", linker(t));
        line("  ldflags = {}", q(flags));
        line("  libs = {}", q(libs));
        line("  what = CXX executable");
        line("build {}: phony {}", t.id, ninja_path(file));
        files_.emplace(t.id, file);
        switch (t.role) {
        case Role::Bin:
            defaults_.push_back(file);
            install_ += std::format("bin\t{}\tbin\n", file.generic_string());
            emit_images(t, file);
            break;
        case Role::Example: groups_[std::string{kExamplesTarget}].push_back(file); break;
        case Role::Bench: groups_[std::string{kBenchesTarget}].push_back(file); break;
        case Role::Fuzz: groups_[std::string{kFuzzTarget}].push_back(file); break;
        case Role::Test: {
            groups_[std::string{kTestsTarget}].push_back(file);
            if (t.harness && *t.harness != "none") {
                if (!s_.target.cross || !s_.runner.empty()) {
                    emit_test_cases(t, t.id, file);
                    break;
                }
                term::warn(std::format("cross-compiling without a `runner`, so the cases of `{}` can't be listed; it "
                                       "runs as one test.",
                                       t.test_name));
            }
            std::string command;
            for (const auto& word : s_.runner) {
                command += " " + bracket(word);
            }
            ctest_ += std::format("add_test({}{} {})\n", bracket(t.test_name), command, bracket(file.generic_string()));
            ctest_ += std::format("set_tests_properties({} PROPERTIES WORKING_DIRECTORY {})\n", bracket(t.test_name),
                                  bracket(t.root.generic_string()));
            if (s_.windows && t.rpath_origin) {
                // Tests stay in the build tree, and Windows has no RPATH: the DLL is found through PATH.
                ctest_ += std::format("set_tests_properties({} PROPERTIES ENVIRONMENT_MODIFICATION {})\n",
                                      bracket(t.test_name),
                                      bracket("PATH=path_list_prepend:" + s_.output_dir.generic_string()));
            }
            break;
        }
        case Role::Library:
        case Role::Tool: break;
        }
        return {};
    }

    /// `binary-formats`: raw images next to a member's binary (`<program>.bin`, `<program>.hex`).
    void emit_images(const PlannedTarget& t, const path& program) {
        if (!t.member || !s_.objcopy) {
            return;
        }
        for (const auto& format : s_.firmware.binary_formats) {
            if (format == "elf") {
                continue; // the program itself
            }
            const auto image = program.parent_path() / (program.stem().string() + "." + format);
            line("build {}: objcopy {}", ninja_path(image), ninja_path(program));
            line("  format = {}", format == "bin" ? "binary" : "ihex");
            defaults_.push_back(image);
        }
    }

    /// Test cases: the script CMake's `cx_test_cases()` writes, with the program's path known,
    /// included by CTestTestfile.cmake, so ctest lists the cases when it runs.
    void emit_test_cases(const PlannedTarget& t, const std::string& target, const path& program) {
        const auto dir = s_.build_dir / "cx-test-cases";
        const auto script = s_.build_dir / "cx_test_cases.cmake";
        const auto include = dir / (target + "-include.cmake");
        const auto listed = dir / std::format("{}-{}.cmake", target, s_.profile.cmake_build_type());
        const auto& name = t.test_name;
        std::string emulator;
        for (const auto& word : s_.runner) {
            emulator += " " + bracket(word);
        }
        std::string body = std::format("set(_cx_exe {})\nset(_cx_out {})\n", bracket(program.generic_string()),
                                       bracket(listed.generic_string()));
        body += "if(NOT EXISTS \"${_cx_exe}\")\n";
        body += std::format("  add_test({} \"${{_cx_exe}}\")\n", bracket(name));
        body += "else()\n";
        body += std::format("  if(NOT EXISTS \"${{_cx_out}}\" OR \"${{_cx_exe}}\" IS_NEWER_THAN \"${{_cx_out}}\" OR {} "
                            "IS_NEWER_THAN \"${{_cx_out}}\" OR {} IS_NEWER_THAN \"${{_cx_out}}\")\n",
                            bracket(include.generic_string()), bracket(script.generic_string()));
        body += std::format("    include({})\n", bracket(script.generic_string()));
        const auto path_prepend =
            s_.windows && t.rpath_origin ? " PATH_PREPEND " + bracket(s_.output_dir.generic_string()) : std::string{};
        body += std::format(
            "    cx_list_test_cases(FRAMEWORK {} EXE \"${{_cx_exe}}\" PROGRAM {} PREFIX {} WORKDIR {} OUT "
            "\"${{_cx_out}}\"{} EMULATOR{})\n",
            *t.harness, bracket(name), bracket(name + "/"), bracket(t.root.generic_string()), path_prepend, emulator);
        body += "  endif()\n  include(\"${_cx_out}\")\nendif()\n";
        output_.files.emplace_back(include, std::move(body));
        if (test_includes_.empty()) {
            output_.files.emplace_back(script, std::string{test_cases_script()});
        }
        test_includes_.push_back(include);
    }

    /// `{bin:<package>/<binary>}`: the build-dependency's program, built in `cx_tools/<package>/`.
    Result<path> tool_program(const std::string& consumer, const std::string& package,
                              const std::string& binary) const {
        // A cross build runs the host's program (built by cx before this build).
        if (const auto host = s_.host_tools.find(package + "/" + binary); host != s_.host_tools.end()) {
            return host->second;
        }
        const bool known =
            std::ranges::any_of(plan_.targets, [&](const PlannedTarget& t) { return t.package == package; });
        if (!known) {
            return fail("`{}` runs `{{bin:{}/{}}}`, but `{}` is not a cx package with binaries", consumer, package,
                        binary, package);
        }
        if (!std::ranges::contains(plan_.tools, package)) {
            return fail("`{}` runs `{{bin:{}/{}}}`, but `{}` is not one of its build-dependencies; add it to "
                        "`[build-dependencies]`",
                        consumer, package, binary, package);
        }
        std::string names;
        for (const auto& t : plan_.targets) {
            if (t.package == package && t.role == build_model::Role::Tool) {
                if (t.name == binary) {
                    return s_.build_dir / kToolsDir / package / (binary + (s_.windows ? ".exe" : ""));
                }
                names += (names.empty() ? "" : ", ") + t.name;
            }
        }
        return fail("`{}` runs `{{bin:{}/{}}}`, but `{}` has no binary `{}` (it has: {})", consumer, package, binary,
                    package, binary, names.empty() ? std::string{"none"} : names);
    }

    /// `[[generate]]`: one build statement each, run in the package's root. Its program is found
    /// now (PATH, a file of the package, or a build-dependency's program built here).
    Result<void> emit_generators() {
        if (!plan_.generators.empty()) {
            line("# --- [[generate]]");
        }
        for (const auto& g : plan_.generators) {
            std::vector<path> programs; // the build-dependencies' programs the step runs
            const auto expand_bins = [&](std::string text) -> Result<std::string> {
                for (const auto& [package, binary] : bin_placeholders(text)) {
                    auto program = tool_program(g.package, package, binary);
                    if (!program) {
                        return forward_error(program);
                    }
                    const auto placeholder = std::format("{{bin:{}/{}}}", package, binary);
                    const auto value = program->generic_string();
                    for (std::size_t pos = 0; (pos = text.find(placeholder, pos)) != std::string::npos;
                         pos += value.size()) {
                        text.replace(pos, placeholder.size(), value);
                    }
                    add_unique(programs, *program);
                }
                return text;
            };
            const auto& tool = g.command.front();
            std::vector<std::string> words;
            if (!bin_placeholders(tool).empty()) {
                auto program = expand_bins(tool);
                if (!program) {
                    return forward_error(program);
                }
                words.push_back(std::move(*program));
            } else {
                std::optional<path> program;
                if (tool.find('/') != std::string::npos || tool.find('\\') != std::string::npos) {
                    const path given{tool};
                    const auto file = given.is_absolute() ? given : g.working_dir / given;
                    if (fs::exists(file)) {
                        program = file;
                    }
                } else {
                    program = process::find_program(tool);
                }
                if (!program) {
                    return fail("the generator `{}` of package `{}` needs `{}`, which was not found; install it (it "
                                "must be in PATH), or change [[generate]] in `{}`",
                                tool, g.package, tool, g.manifest.string());
                }
                words.push_back(program->generic_string());
            }
            for (std::size_t i = 1; i < g.command.size(); ++i) {
                auto arg = expand_bins(g.command[i]);
                if (!arg) {
                    return forward_error(arg);
                }
                words.push_back(std::move(*arg));
            }
            line("build{}: generate{}{}", paths(g.outputs), paths(g.inputs),
                 programs.empty() ? std::string{} : " |" + paths(programs));
            if (s_.windows) {
                line("  cmd = cmd /c cd /d {} && {}", q({g.working_dir.string()}), q(words));
            } else {
                line("  cmd = cd {} && {}", q({g.working_dir.generic_string()}), q(words));
            }
            line("  what = {}",
                 escape_value(std::format("Generating {} for {}",
                                          g.outputs.empty() ? std::string{} : g.outputs.front().filename().string(),
                                          g.package)));
            auto& mine = generated_by_[g.package];
            mine.insert(mine.end(), g.outputs.begin(), g.outputs.end());
            generated_.insert(generated_.end(), g.outputs.begin(), g.outputs.end());
        }
        for (const auto& [package, files] : generated_by_) {
            line("build {}: phony{}", generator_target(package), paths(files));
        }
        if (!plan_.generators.empty()) {
            line("");
        }
        return {};
    }

    /// The collate step of P1689 mode: every scan in, the dyndep file and the objects' maps out.
    void emit_collate() {
        if (!dyndep_) {
            return;
        }
        std::vector<std::string> cmd{s_.cx_program.string(),   "__ninja-dyndep", "--dd",
                                     std::string{kDyndepFile}, "--bmi-dir",      (s_.build_dir / "modules").string()};
        if (gcc()) {
            cmd.emplace_back("--gcc");
        } else if (msvc()) {
            cmd.emplace_back("--msvc");
        }
        if (s_.std_module) {
            for (const auto& [name, bmi] : s_.std_module->bmis) {
                cmd.insert(cmd.end(), {"--module", name + "=" + bmi.string()});
            }
        }
        line("# --- C++ modules, from the compilers' P1689 scans");
        line("build {} |{}: collate{}", kDyndepFile, paths(modmaps_), paths(ddi_files_));
        line("  cmd = {}", q(cmd));
        line("");
    }

    void finish() {
        emit_collate();
        line("# --- groups");
        for (const auto name : {kTestsTarget, kExamplesTarget, kBenchesTarget, kFuzzTarget}) {
            line("build {}: phony{}", name, paths(groups_[std::string{name}]));
        }
        // What `cx check` builds before checking: generated files, the module interfaces importers need,
        // and the dependencies CMake builds (configure, SCons: their headers exist only once installed).
        std::vector<path> prepare = generated_;
        if (!s_.cmake_build.empty()) {
            prepare.emplace_back("cx_cmake_dependencies");
        }
        if (dyndep_) {
            prepare.emplace_back(kDyndepFile); // the module maps the compile commands name
        }
        prepare.insert(prepare.end(), module_objects_.begin(), module_objects_.end());
        for (const auto& [name, list] : providers_) {
            for (const auto& provider : list) {
                if (!provider.package.empty()) {
                    prepare.push_back(provider.bmi);
                }
            }
        }
        line("build {}: phony{}", kCheckTarget, paths(prepare));
        line("");
        line("default{}", defaults_.empty() ? std::string{" "} + std::string{kCheckTarget} : paths(defaults_));
        output_.build_ninja = std::move(out_);
        commands_.insert(commands_.end(), s_.cmake_commands.begin(), s_.cmake_commands.end());
        output_.compile_commands = json::Value{std::move(commands_)}.pretty() + "\n";
        // How `cx test --coverage` reads the results: the back end and the compiler its tools must match.
        if (s_.profile.coverage) {
            output_.files.emplace_back(s_.build_dir / "cx-coverage.txt",
                                       std::format("backend={}\ncompiler={}\nversion={}\n", gcc() ? "gcc" : "llvm",
                                                   s_.cxx.program.generic_string(), s_.cxx.version));
        }
        // CMake's TEST_INCLUDE_FILES: included before the plain tests, as CMake writes them, so ctest (and
        // `cx test --list`) lists the tests in the same order with either backend.
        std::string includes;
        for (const auto& include : test_includes_) {
            includes += std::format("include({})\n", bracket(include.generic_string()));
        }
        output_.ctest_file = "# Generated by cx (the Ninja backend): the tests ctest runs.\n" + includes + ctest_;
        output_.install_list = std::move(install_);
        // The same list the generated CMake writes, for the remote artifact store.
        std::string artifacts;
        for (const auto& dir : artifact_dirs_) {
            artifacts += dir.generic_string() + "\n";
        }
        output_.files.emplace_back(s_.build_dir / "cx-artifacts.txt", std::move(artifacts));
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

std::optional<std::string> unsupported(const build_model::Plan& plan, const Request& request) {
    if (!plan.unsupported_by_ninja.empty()) {
        return plan.unsupported_by_ninja.front();
    }
    if (request.install_lib) {
        return std::string{"`cx install --lib` installs the library with CMake's package files"};
    }
    return std::nullopt;
}

std::variant<TargetFlags, std::string> target_flags(const std::map<std::string, std::string>& defines) {
#ifdef __APPLE__
    constexpr std::string_view host_system = "Darwin";
#elif defined(_WIN32)
    constexpr std::string_view host_system = "Windows";
#else
    constexpr std::string_view host_system = "Linux";
#endif
    TargetFlags out;
    // CMake splits these strings into arguments; quotes would need its rules, so they aren't translated.
    const auto split = [](std::string_view text) -> std::optional<std::vector<std::string>> {
        if (text.find_first_of("\"'\\$") != std::string_view::npos) {
            return std::nullopt;
        }
        std::vector<std::string> words;
        std::string word;
        for (const char c : text) {
            if (c == ' ' || c == '\t' || c == '\n') {
                if (!word.empty()) {
                    words.push_back(std::move(word));
                    word.clear();
                }
            } else {
                word += c;
            }
        }
        if (!word.empty()) {
            words.push_back(std::move(word));
        }
        return words;
    };
    for (const auto& [key, value] : defines) {
        const auto refused = std::format("the target sets `cmake-defines` key `{}`, which the Ninja backend doesn't "
                                         "translate",
                                         key);
        if (key == "CMAKE_SYSTEM_NAME") {
            // "Generic": bare metal, whose programs and flags cx knows (the presets' cross compilers).
            if (value != host_system && value != "Generic") {
                return std::format("the target's system is `{}` (`CMAKE_SYSTEM_NAME`), not the host's", value);
            }
            out.cross = true;
        } else if (key == "CMAKE_SYSTEM_PROCESSOR" || key == "CMAKE_TRY_COMPILE_TARGET_TYPE") {
            // Read by toolchain files and project code, neither of which this backend has.
        } else if (key == "CMAKE_C_COMPILER_TARGET" || key == "CMAKE_CXX_COMPILER_TARGET") {
            if (!out.compiler_target.empty() && out.compiler_target != value) {
                return std::string{"the target's C and C++ compilers have different targets "
                                   "(`CMAKE_<LANG>_COMPILER_TARGET`)"};
            }
            out.compiler_target = value;
        } else if (key == "CMAKE_C_FLAGS_INIT" || key == "CMAKE_CXX_FLAGS_INIT" ||
                   key == "CMAKE_EXE_LINKER_FLAGS_INIT" || key == "CMAKE_SHARED_LINKER_FLAGS_INIT") {
            auto words = split(value);
            if (!words) {
                return refused + " (quotes or variables)";
            }
            if (key == "CMAKE_C_FLAGS_INIT") {
                out.flags_init[Language::C] = std::move(*words);
            } else if (key == "CMAKE_CXX_FLAGS_INIT") {
                out.flags_init[Language::Cxx] = std::move(*words);
            } else if (key == "CMAKE_EXE_LINKER_FLAGS_INIT") {
                out.exe_linker_flags_init = std::move(*words);
            } else {
                out.shared_linker_flags_init = std::move(*words);
            }
        } else if (key == "CMAKE_ASM_FLAGS_INIT") {
            // This backend compiles no assembly.
        } else {
            return refused;
        }
    }
    return out;
}

Result<void> copy_file(const path& from, const path& to) {
    return fs::read_file(from).and_then([&](const std::string& bytes) { return fs::write_file(to, bytes); });
}

Result<void> store_artifact(const path& dir, const std::string& name, const path& library, const path& header) {
    const auto tmp = path{dir.string() + ".tmp"};
    (void)fs::remove_all(tmp);
    return ninja_gen::copy_file(library, tmp / "library.a")
        .and_then([&] { return ninja_gen::copy_file(header, tmp / "export" / name / header.filename()); })
        .and_then([&] { return fs::write_file(tmp / "cx-artifact.ok", ""); })
        .and_then([&] {
            (void)fs::remove_all(dir);
            return fs::rename(tmp, dir);
        });
}

Result<void> collate(const CollateOptions& options) {
    struct Rule {
        std::string output;
        std::vector<std::string> provides;
        std::vector<std::string> requires_;
    };
    std::vector<Rule> rules;
    std::map<std::string, path> bmis;
    std::map<std::string, std::vector<std::string>> imports;
    std::map<std::string, std::string> provider_of;
    for (const auto& [name, bmi] : options.prebuilt) {
        bmis.emplace(name, bmi);
    }
    if (bmis.contains("std.compat")) {
        imports["std.compat"] = {"std"};
    }
    const auto text_of = [](const json::Value& v, std::string_view key) {
        const auto* found = v.find(key);
        return found != nullptr && found->as_string() != nullptr ? *found->as_string() : std::string{};
    };
    for (const auto& scan : options.scans) {
        auto parsed = fs::read_file(scan).and_then([](const std::string& text) { return json::parse(text); });
        if (!parsed) {
            return fail("could not read the module scan `{}`: {}", scan.string(), parsed.error().message());
        }
        const auto* list = parsed->find("rules");
        if (list == nullptr || list->as_array() == nullptr) {
            continue;
        }
        for (const auto& r : *list->as_array()) {
            Rule rule{.output = text_of(r, "primary-output"), .provides = {}, .requires_ = {}};
            if (const auto* provides = r.find("provides"); provides != nullptr && provides->as_array() != nullptr) {
                for (const auto& p : *provides->as_array()) {
                    rule.provides.push_back(text_of(p, "logical-name"));
                }
            }
            if (const auto* req = r.find("requires"); req != nullptr && req->as_array() != nullptr) {
                for (const auto& q : *req->as_array()) {
                    const auto lookup = text_of(q, "lookup-method");
                    if (!lookup.empty() && lookup != "by-name") {
                        return fail("`{}` imports the header unit `{}`; cx builds named modules only (`import name;`), "
                                    "so `#include` it instead",
                                    rule.output, text_of(q, "logical-name"));
                    }
                    rule.requires_.push_back(text_of(q, "logical-name"));
                }
            }
            for (const auto& name : rule.provides) {
                if (const auto [it, inserted] = provider_of.emplace(name, rule.output); !inserted) {
                    return fail("both `{}` and `{}` provide the module `{}`", it->second, rule.output, name);
                }
                auto file = name;
                std::ranges::replace(file, ':', '-');
                bmis[name] = options.bmi_dir / (file + (options.gcc ? ".gcm" : options.msvc ? ".ifc" : ".pcm"));
                imports[name] = rule.requires_;
            }
            rules.push_back(std::move(rule));
        }
    }
    std::string dyndep = "ninja_dyndep_version = 1\n";
    for (const auto& rule : rules) {
        // Every module the object reads: what it imports, and what those import.
        std::vector<std::string> closure;
        std::vector<std::string> todo = rule.requires_;
        while (!todo.empty()) {
            const auto name = todo.back();
            todo.pop_back();
            if (std::ranges::contains(closure, name)) {
                continue;
            }
            if (!bmis.contains(name)) {
                if (name == "std" || name == "std.compat") {
                    return fail("`{}` imports `{}`, but its package doesn't set `import-std = true`; add it to "
                                "`[package]`",
                                rule.output, name);
                }
                return fail("`{}` imports the module `{}`, which no package of the build provides", rule.output, name);
            }
            closure.push_back(name);
            if (const auto it = imports.find(name); it != imports.end()) {
                todo.insert(todo.end(), it->second.begin(), it->second.end());
            }
        }
        std::ranges::sort(closure);
        std::string map;
        std::vector<path> inputs;
        for (const auto& name : closure) {
            const auto& bmi = bmis[name];
            inputs.push_back(bmi);
            map += options.gcc    ? std::format("{} {}\n", name, bmi.generic_string())
                   : options.msvc ? std::format("/reference {}={}\n", name, bmi.generic_string())
                                  : std::format("-fmodule-file={}={}\n", name, bmi.generic_string());
        }
        std::vector<path> outputs;
        for (const auto& name : rule.provides) {
            const auto& bmi = bmis[name];
            outputs.push_back(bmi);
            map += options.gcc    ? std::format("{} {}\n", name, bmi.generic_string())
                   : options.msvc ? std::format("/ifcOutput {}\n", bmi.generic_string())
                                  : std::format("-fmodule-output={}\n", bmi.generic_string());
        }
        dyndep += std::format("build {}{}: dyndep{}\n", ninja_path(rule.output),
                              outputs.empty() ? std::string{} : " |" + paths(outputs),
                              inputs.empty() ? std::string{} : " |" + paths(inputs));
        if (auto written = fs::write_if_changed(path{rule.output + ".modmap"}, map); !written) {
            return forward_error(written);
        }
    }
    return fs::write_if_changed(options.dyndep, dyndep).transform([](bool) {});
}

std::string toolchain_identity(const Settings& settings) {
    const auto& p = settings.profile;
    std::vector<std::string> parts{"ninja"};
    const auto add_compiler = [&](const std::optional<std::reference_wrapper<const std_module::Compiler>>& c) {
        parts.push_back(c ? std::string{c->get().describe()} : std::string{});
        parts.push_back(c ? c->get().version : std::string{});
        parts.push_back(c ? c->get().program.generic_string() : std::string{});
    };
    add_compiler(std::cref(settings.cxx));
    add_compiler(settings.cc ? std::optional{std::cref(*settings.cc)} : std::nullopt);
    parts.emplace_back(p.cmake_build_type());
    parts.emplace_back(p.lto ? "lto" : "");
    parts.push_back(settings.sysroot ? settings.sysroot->generic_string() : std::string{});
    parts.push_back(settings.target.compiler_target);
    parts.push_back(settings.apple_arch);
    parts.emplace_back(settings.firmware.freestanding ? "freestanding" : "");
    std::string sanitizers;
    for (const auto& s : p.sanitizers) {
        sanitizers += s + ",";
    }
    parts.push_back(sanitizers);
    for (const auto& [language, flags] : settings.target.flags_init) {
        for (const auto& f : flags) {
            parts.push_back(std::format("{}:{}", language == Language::C ? "c" : "c++", f));
        }
    }
    if (p.reproducible) {
        for (const auto& map : settings.prefix_maps) {
            parts.push_back("map:" + map);
        }
    }
    // CMake's flags for every compile: a toolchain file's, and those of CFLAGS and CXXFLAGS.
    if (const auto& t = settings.cmake_toolchain) {
        for (const auto& [language, flags] : t->compile_flags) {
            for (const auto& f : flags) {
                parts.push_back(std::format("{}:{}", language == Language::C ? "c" : "c++", f));
            }
        }
        for (const auto& d : t->defines) {
            parts.push_back("define:" + d);
        }
        for (const auto& include : t->includes) {
            parts.push_back("include:" + include.dir.generic_string());
        }
    }
    // GPU code also depends on the GPU compiler and its architectures (in its flags).
    for (const auto& [language, gpu] : settings.gpu) {
        parts.push_back(language + ":" + gpu.id + ":" + gpu.compiler.generic_string());
        parts.insert(parts.end(), gpu.flags.begin(), gpu.flags.end());
    }
    std::string out;
    for (const auto& part : parts) {
        out += (out.empty() ? "" : "|") + part;
    }
    return out;
}

std::optional<std::string> unsupported_compiler(const std_module::Compiler& compiler) {
    // On Windows only MSVC (cl): GCC's and Clang's rules there would need another shell and naming.
    const bool windows = windows_host();
    switch (compiler.kind) {
    case std_module::Kind::Gcc:
    case std_module::Kind::Clang:
    case std_module::Kind::AppleClang:
        if (!windows) {
            return std::nullopt;
        }
        break;
    case std_module::Kind::Msvc:
        if (windows) {
            return std::nullopt;
        }
        break;
    case std_module::Kind::Other: break;
    }
    return std::format("the compiler `{}` is {}, and the Ninja backend supports {}", compiler.program.string(),
                       compiler.describe(), windows ? "MSVC on Windows" : "GCC and Clang");
}

std::optional<std::string> unsupported_modules(const std_module::Compiler& compiler) {
    // The compilers CMake can scan for modules, so that both backends build the same projects; for
    // the others, CMake's error says what to use instead. AppleClang has no C++20 named modules.
    const auto major = [&] {
        int value = 0;
        (void)std::from_chars(compiler.version.data(), compiler.version.data() + compiler.version.size(), value);
        return value;
    }();
    const auto minor = [&] {
        int value = 0;
        if (const auto dot = compiler.version.find('.'); dot != std::string::npos) {
            (void)std::from_chars(compiler.version.data() + dot + 1,
                                  compiler.version.data() + compiler.version.size(), value);
        }
        return value;
    }();
    bool ok = false;
    switch (compiler.kind) {
    case std_module::Kind::Gcc: ok = major >= 14; break;
    case std_module::Kind::Clang: ok = major >= 16; break;
    case std_module::Kind::Msvc: ok = major > 19 || (major == 19 && minor >= 34); break;
    case std_module::Kind::AppleClang:
    case std_module::Kind::Other: break;
    }
    if (ok) {
        return std::nullopt;
    }
    return std::format("{} can't build C++20 modules", compiler.describe());
}

std::optional<std::string> unsupported_for(const build_model::Plan& plan, const cfg::Platform& platform) {
    if (platform.os != "windows" || platform.env != "gnu") {
        return std::nullopt;
    }
    const auto dll = std::ranges::find_if(plan.targets, [](const build_model::PlannedTarget& t) {
        return t.kind == build_model::TargetKind::SharedLibrary && !t.skipped;
    });
    if (dll == plan.targets.end()) {
        return std::nullopt;
    }
    return std::format("`{}` is a DLL, and the Ninja backend builds those only with MSVC", dll->package);
}

std::optional<std::string> unsupported_with(const Profile& profile, const std_module::Compiler& compiler) {
    // CMake's errors say what to use instead.
    if (profile.fuzz && compiler.kind != std_module::Kind::Clang && compiler.kind != std_module::Kind::AppleClang) {
        return std::string{"fuzzing needs Clang's libFuzzer"};
    }
    if (compiler.kind != std_module::Kind::Msvc) {
        return std::nullopt;
    }
    if (profile.coverage) {
        return std::string{"coverage needs Clang or GCC"};
    }
    if (std::ranges::any_of(profile.sanitizers, [](const std::string& s) { return s != "address"; })) {
        return std::string{"MSVC has only the address sanitizer"};
    }
    // cl finds its headers and libraries through the developer environment.
    if (std::getenv("INCLUDE") == nullptr || std::getenv("LIB") == nullptr) {
        return std::string{"MSVC needs its developer environment (`INCLUDE` and `LIB`): run cx from a Developer "
                           "Command Prompt, or use the CMake backend's Visual Studio generator"};
    }
    return std::nullopt;
}

Result<Output> generate(const build_model::Plan& plan, const Settings& settings) {
    return Writer{plan, settings}.run();
}

ModuleInfo scan_modules(std::string_view text) { return ModuleScanner{text}.run(); }

std::string export_header(std::string_view id, std::string_view define_symbol, bool msvc) {
    const auto u = upper(id);
    if (msvc) {
        // generate_export_header()'s text for MSVC.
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
#      define {0}_EXPORT __declspec(dllexport)
#    else
        /* We are using this library */
#      define {0}_EXPORT __declspec(dllimport)
#    endif
#  endif

#  ifndef {0}_NO_EXPORT
#    define {0}_NO_EXPORT 
#  endif
#endif

#ifndef {0}_DEPRECATED
#  define {0}_DEPRECATED __declspec(deprecated)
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

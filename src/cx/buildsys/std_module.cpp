/**
 * @file std_module.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief `import std`: probing compilers, finding the module sources, and building the cached BMIs.
 */
#include "cx/buildsys/std_module.hpp"

#include "cx/buildsys/cache.hpp"
#include "cx/formats/json.hpp"
#include "cx/formats/sha256.hpp"
#include "cx/support/fs.hpp"
#include "cx/support/process.hpp"
#include "cx/support/term.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <format>
#include <iostream>
#include <map>
#include <mutex>
#include <optional>
#include <print>
#include <random>
#include <ranges>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

namespace cx::std_module {
namespace {

using std::filesystem::path;

constexpr std::string_view kMarker = ".cx-std-module.toml";

/// The value of `#define NAME VALUE` in `-dM` output, if NAME is defined.
std::optional<std::string> macro(std::string_view macros, std::string_view name) {
    const auto prefix = std::format("#define {} ", name);
    for (auto part : macros | std::views::split('\n')) {
        std::string_view line{part.begin(), part.end()};
        if (line.ends_with('\r')) {
            line.remove_suffix(1);
        }
        if (line.starts_with(prefix)) {
            return std::string{line.substr(prefix.size())};
        }
        if (line == std::format("#define {}", name)) {
            return std::string{};
        }
    }
    return std::nullopt;
}

int number(const std::optional<std::string>& text) {
    int value = 0;
    if (text) {
        const auto* end = text->data() + text->size();
        (void)std::from_chars(text->data(), end, value);
    }
    return value;
}

/// The leading `major.minor...` of a version, as numbers.
std::vector<int> parts(std::string_view version) {
    std::vector<int> out;
    for (auto part : version | std::views::split('.')) {
        out.push_back(number(std::string{part.begin(), part.end()}));
    }
    return out;
}

bool at_least(std::string_view version, std::vector<int> want) {
    auto have = parts(version);
    have.resize(std::max(have.size(), want.size()), 0);
    want.resize(have.size(), 0);
    return have >= want;
}

bool is_msvc_driver(const path& program) {
    auto stem = program.stem().string();
    std::ranges::transform(stem, stem.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return stem == "cl" || stem == "clang-cl";
}

std::string random_suffix() {
    std::random_device rd;
    return fs::hex((std::uint64_t{rd()} << 32) | rd());
}

/// Seconds since the epoch of a file's last change (0 when it can't be read).
std::int64_t mtime(const path& file) {
    std::error_code ec;
    const auto real = std::filesystem::canonical(file, ec);
    const auto time = std::filesystem::last_write_time(ec ? file : real, ec);
    return ec ? 0 : fs::unix_seconds(time);
}

std::string bmi_extension(Kind kind) {
    switch (kind) {
    case Kind::Gcc: return ".gcm";
    case Kind::Msvc: return ".ifc";
    case Kind::Clang:
    case Kind::AppleClang:
    case Kind::Other: return ".pcm";
    }
    return ".pcm";
}

std::string object_extension(Kind kind) { return kind == Kind::Msvc ? ".obj" : ".o"; }

/// `-stdlib=...`, the only flag that changes where the module sources are.
std::vector<std::string> library_flags(const std::vector<std::string>& flags) {
    std::vector<std::string> out;
    for (const auto& f : flags) {
        if (f.starts_with("-stdlib=")) {
            out.push_back(f);
        }
    }
    return out;
}

/// What `<cxx> -print-file-name=<name>` says: a path, or the bare name when it isn't found.
std::optional<path> print_file_name(const Compiler& compiler, const std::vector<std::string>& flags,
                                    std::string_view name) {
    std::vector<std::string> argv{compiler.program.string()};
    for (const auto& f : library_flags(flags)) {
        argv.push_back(f);
    }
    argv.push_back(std::format("-print-file-name={}", name));
    auto out = process::run(argv, {.capture_stdout = true, .silence_stderr = true});
    if (!out || !out->ok()) {
        return std::nullopt;
    }
    auto text = out->stdout_text;
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r' || text.back() == ' ')) {
        text.pop_back();
    }
    if (text.empty() || text == name || !fs::is_regular_file(path{text})) {
        return std::nullopt;
    }
    return path{text}.lexically_normal();
}

Result<std::vector<Module>> read_modules_json(const path& file) {
    return fs::read_file(file).and_then([&](const std::string& text) { return parse_modules_json(text, file); });
}

/// MSVC: `<VCToolsInstallDir>/modules/std.ixx`, from the environment or the compiler's path
/// (`<VCToolsInstallDir>/bin/Host<arch>/<arch>/cl.exe`).
Result<std::vector<Module>> msvc_sources(const Compiler& compiler) {
    std::vector<path> roots;
    if (const char* dir = std::getenv("VCToolsInstallDir"); dir != nullptr && *dir != '\0') {
        roots.emplace_back(dir);
    }
    roots.push_back(compiler.program.parent_path().parent_path().parent_path().parent_path());
    for (const auto& root : roots) {
        const auto std_ixx = root / "modules" / "std.ixx";
        if (fs::is_regular_file(std_ixx)) {
            std::vector<Module> out{{.name = "std", .source = std_ixx}};
            if (const auto compat = root / "modules" / "std.compat.ixx"; fs::is_regular_file(compat)) {
                out.push_back({.name = "std.compat", .source = compat});
            }
            return out;
        }
    }
    return fail("MSVC's `modules/std.ixx` was not found next to `{}`; install the \"C++ Modules for v143 build "
                "tools\" component of Visual Studio, or run cx from a developer prompt",
                compiler.program.string());
}

/// The standard flag of a compiler for a C++ standard.
std::string standard_flag(Kind kind, int standard) {
    if (kind == Kind::Msvc) {
        return "/std:c++latest";
    }
    return std::format("-std=c++{}", standard);
}

/** The first line of a kept probe: a different format is asked again. */
constexpr std::string_view kProbeFormat = "cx-compiler-probe 2";

/// What identifies a compiler's program on disk: its real path (symbolic links resolved, as
/// `/usr/bin/c++` is), size and modification time. Nothing when it can't be read: then the
/// answer isn't kept.
std::optional<std::string> program_stamp(const path& program) {
    std::error_code ec;
    const auto real = std::filesystem::canonical(program, ec);
    if (ec) {
        return std::nullopt;
    }
    const auto size = std::filesystem::file_size(real, ec);
    if (ec) {
        return std::nullopt;
    }
    const auto time = std::filesystem::last_write_time(real, ec);
    if (ec) {
        return std::nullopt;
    }
    return std::format("{}\n{}\n{}", real.generic_string(), size, time.time_since_epoch().count());
}

/// The file a probe of `key` is kept in.
path probe_file(const path& cache_dir, std::string_view key) {
    return cache_dir / std::format("{}.txt", fs::hex(fs::fnv1a(key)));
}

/// The kept predefined macros of `key`, when the program hasn't changed since.
std::optional<std::string> kept_macros(const path& file, std::string_view key, std::string_view stamp) {
    auto text = fs::read_file(file);
    if (!text) {
        return std::nullopt;
    }
    const auto head = std::format("{}\n{}\n{}\n", kProbeFormat, key, stamp);
    if (!text->starts_with(head)) {
        return std::nullopt;
    }
    return text->substr(head.size());
}

} // namespace

std::string_view name(Library library) {
    switch (library) {
    case Library::Libstdcxx: return "libstdc++";
    case Library::Libcxx: return "libc++";
    case Library::MsvcStl: return "the MSVC STL";
    case Library::Unknown: return "an unknown standard library";
    }
    return "";
}

std::string Compiler::describe() const {
    std::string_view family;
    switch (kind) {
    case Kind::Gcc: family = "GCC"; break;
    case Kind::Clang: family = "Clang"; break;
    case Kind::AppleClang: family = "Apple Clang"; break;
    case Kind::Msvc: family = "MSVC"; break;
    case Kind::Other: family = "an unknown compiler"; break;
    }
    auto text = version.empty() ? std::string{family} : std::format("{} {}", family, version);
    if (library != Library::Unknown && kind != Kind::Msvc) {
        text += std::format(" with {}", name(library));
        if (library == Library::Libstdcxx && library_release > 0) {
            text += std::format(" {}", library_release);
        }
    }
    return text;
}

std::string msvc_macros(std::string_view preprocessed) {
    // `cx_<name> = "<value>"`; a macro the compiler doesn't define stays as its own name.
    const auto value = [&](std::string_view name) -> std::string {
        const auto prefix = std::format("cx_{} = \"", name);
        const auto at = preprocessed.find(prefix);
        if (at == std::string_view::npos) {
            return {};
        }
        const auto rest = preprocessed.substr(at + prefix.size());
        const auto text = rest.substr(0, rest.find('"'));
        return !text.empty() && text.front() >= '0' && text.front() <= '9' ? std::string{text} : std::string{};
    };
    std::string out;
    if (const auto version = value("msc_full_ver"); !version.empty()) {
        out += std::format("#define _MSC_FULL_VER {}\n#define _MSVC_STL_VERSION 1\n", version);
    }
    if (const auto major = value("clang_major"); !major.empty()) {
        // clang-cl defines MSVC's macros too.
        out += std::format("#define __clang__ 1\n#define __clang_major__ {}\n#define __clang_minor__ {}\n"
                           "#define __clang_patchlevel__ {}\n",
                           major, value("clang_minor"), value("clang_patch"));
    }
    return out;
}

Compiler parse_predefines(std::string_view macros) {
    Compiler out;
    if (macro(macros, "__clang__")) {
        out.kind = macro(macros, "__apple_build_version__") ? Kind::AppleClang : Kind::Clang;
        out.version =
            std::format("{}.{}.{}", number(macro(macros, "__clang_major__")), number(macro(macros, "__clang_minor__")),
                        number(macro(macros, "__clang_patchlevel__")));
    } else if (macro(macros, "__GNUC__")) {
        out.kind = Kind::Gcc;
        out.version =
            std::format("{}.{}.{}", number(macro(macros, "__GNUC__")), number(macro(macros, "__GNUC_MINOR__")),
                        number(macro(macros, "__GNUC_PATCHLEVEL__")));
    } else if (const auto full = macro(macros, "_MSC_FULL_VER")) {
        out.kind = Kind::Msvc;
        // 194435207 -> 19.44.35207
        if (full->size() >= 5) {
            out.version = std::format("{}.{}.{}", full->substr(0, 2), full->substr(2, 2), full->substr(4));
        }
    }
    if (macro(macros, "_LIBCPP_VERSION")) {
        out.library = Library::Libcxx;
    } else if (macro(macros, "__GLIBCXX__")) {
        out.library = Library::Libstdcxx;
        out.library_release = number(macro(macros, "_GLIBCXX_RELEASE"));
    } else if (macro(macros, "_MSVC_STL_VERSION") || out.kind == Kind::Msvc) {
        out.library = Library::MsvcStl;
    }
    return out;
}

Result<Compiler> probe(const path& cxx, const std::vector<std::string>& flags, const std::optional<path>& cache_dir) {
    static std::mutex mutex;
    static std::map<std::string, Compiler> seen;
    auto key = cxx.string();
    for (const auto& f : library_flags(flags)) {
        key += '\n' + f;
    }
    {
        const std::lock_guard lock{mutex};
        if (const auto it = seen.find(key); it != seen.end()) {
            return it->second;
        }
    }
    const auto remember = [&](std::string_view text) {
        auto compiler = parse_predefines(text);
        compiler.program = cxx;
        const std::lock_guard lock{mutex};
        seen.emplace(key, compiler);
        return compiler;
    };
    // An earlier run's answer, while the program is the same file.
    const auto stamp = cache_dir ? program_stamp(cxx) : std::nullopt;
    if (stamp) {
        if (auto kept = kept_macros(probe_file(*cache_dir, key), key, *stamp)) {
            return remember(*kept);
        }
    }
    Result<std::string> macros = std::string{};
    if (is_msvc_driver(cxx)) {
        // cl has no -dM: preprocess a file that names the macros.
        auto root = cache_root();
        if (!root) {
            return forward_error(root);
        }
        const auto file = *root / std::format(".probe-{}.cpp", random_suffix());
        macros = fs::create_directories(*root)
                     .and_then([&] {
                         return fs::write_file(file, "#include <version>\n#define CX_Q(x) #x\n#define CX_S(x) CX_Q(x)\n"
                                                     "cx_msc_full_ver = CX_S(_MSC_FULL_VER)\n"
                                                     "cx_clang_major = CX_S(__clang_major__)\n"
                                                     "cx_clang_minor = CX_S(__clang_minor__)\n"
                                                     "cx_clang_patch = CX_S(__clang_patchlevel__)\n");
                     })
                     .and_then([&] {
                         return process::run_checked({cxx.string(), "/nologo", "/EP", file.string()},
                                                     {.capture_stdout = true, .silence_stderr = true});
                     })
                     .transform([](const process::Output& out) { return msvc_macros(out.stdout_text); });
        (void)fs::remove_file(file);
    } else {
        std::vector<std::string> argv{cxx.string()};
        for (const auto& f : library_flags(flags)) {
            argv.push_back(f);
        }
        argv.insert(argv.end(), {"-x", "c++", "-dM", "-E", "-"});
        macros =
            process::run_checked(
                argv, {.capture_stdout = true, .silence_stderr = true, .input = std::string{"#include <version>\n"}})
                .transform([](const process::Output& out) { return out.stdout_text; });
    }
    if (!macros) {
        return fail("could not ask the C++ compiler `{}` what it is: {}", cxx.string(), macros.error().message());
    }
    if (stamp) {
        // Only a cache: a file that can't be written means asking again next time.
        (void)fs::write_file(probe_file(*cache_dir, key),
                             std::format("{}\n{}\n{}\n{}", kProbeFormat, key, *stamp, *macros));
    }
    return remember(*macros);
}

Result<void> check_supported(const Compiler& c) {
    bool ok = false;
    switch (c.kind) {
    case Kind::Clang:
        ok = c.library == Library::Libcxx      ? at_least(c.version, {18})
             : c.library == Library::Libstdcxx ? at_least(c.version, {19}) && c.library_release >= 15
                                               : false;
        break;
    case Kind::Gcc: ok = at_least(c.version, {15}) && c.library == Library::Libstdcxx; break;
    case Kind::Msvc: ok = at_least(c.version, {19, 35}); break;
    case Kind::AppleClang:
    case Kind::Other: ok = false; break;
    }
    if (ok) {
        return {};
    }
    return fail("`import std` needs Clang 18 or newer with libc++, Clang 19 or newer or GCC 15 or newer with "
                "libstdc++ 15 or newer, or MSVC 19.35 (Visual Studio 17.5) or newer, but the C++ compiler is {} "
                "(`{}`); choose one with `[toolchain] compiler = \"clang@22\"` (and `-stdlib=libc++` in "
                "`[build] flags` where the system's libstdc++ is older than 15), `toolchain.cxx` or CXX",
                c.describe(), c.program.string());
}

Result<std::vector<Module>> parse_modules_json(std::string_view text, const path& file) {
    auto doc = json::parse(text);
    if (!doc) {
        return fail("`{}` is not valid JSON: {}", file.string(), doc.error().message());
    }
    const auto* modules = doc->find("modules");
    if (modules == nullptr || modules->as_array() == nullptr) {
        return fail("`{}` has no `modules` list", file.string());
    }
    const auto base = file.parent_path();
    std::vector<Module> out;
    for (const auto& entry : *modules->as_array()) {
        const auto* logical = entry.find("logical-name");
        const auto* source = entry.find("source-path");
        if (logical == nullptr || source == nullptr || logical->as_string() == nullptr ||
            source->as_string() == nullptr) {
            continue;
        }
        const path given{*source->as_string()};
        Module m{.name = *logical->as_string(),
                 .source = (given.is_absolute() ? given : base / given).lexically_normal()};
        if (const auto* local = entry.find("local-arguments")) {
            if (const auto* dirs = local->find("system-include-directories"); dirs != nullptr && dirs->as_array()) {
                for (const auto& d : *dirs->as_array()) {
                    if (const auto* s = d.as_string()) {
                        const path dir{*s};
                        m.include_dirs.push_back((dir.is_absolute() ? dir : base / dir).lexically_normal());
                    }
                }
            }
        }
        out.push_back(std::move(m));
    }
    std::ranges::stable_sort(out, [](const Module& a, const Module& b) { return a.name == "std" && b.name != "std"; });
    if (out.empty() || out.front().name != "std") {
        return fail("`{}` lists no `std` module", file.string());
    }
    return out;
}

Result<std::vector<Module>> find_sources(const Compiler& compiler, const std::vector<std::string>& flags) {
    if (compiler.kind == Kind::Msvc) {
        return msvc_sources(compiler);
    }
    const auto json_name = compiler.library == Library::Libcxx ? "libc++.modules.json" : "libstdc++.modules.json";
    const auto file = print_file_name(compiler, flags, json_name);
    if (!file) {
        return fail("{} (`{}`) has no `{}`, which lists the standard library's module sources; {}", compiler.describe(),
                    compiler.program.string(), json_name,
                    compiler.library == Library::Libcxx
                        ? "install libc++'s module files (on Debian and Ubuntu: the libc++-<version>-dev package)"
                        : "install GCC 15 or newer (its libstdc++ ships them)");
    }
    return read_modules_json(*file).and_then([&](std::vector<Module> modules) -> Result<std::vector<Module>> {
        for (const auto& m : modules) {
            if (!fs::is_regular_file(m.source)) {
                return fail("`{}` names `{}` for module `{}`, which doesn't exist", file->string(), m.source.string(),
                            m.name);
            }
        }
        return modules;
    });
}

std::vector<std::string> identity_flags(const std::vector<std::string>& flags) {
    static constexpr std::array<std::string_view, 21> kPrefixes{"-fsanitize",
                                                                "-fno-sanitize",
                                                                "-fexceptions",
                                                                "-fno-exceptions",
                                                                "-frtti",
                                                                "-fno-rtti",
                                                                "-stdlib=",
                                                                "--target=",
                                                                "--sysroot",
                                                                "-isysroot",
                                                                "-m",
                                                                "-D_GLIBCXX",
                                                                "-U_GLIBCXX",
                                                                "-D_LIBCPP",
                                                                "-U_LIBCPP",
                                                                "-ffreestanding",
                                                                "-fno-char8_t",
                                                                "-funsigned-char",
                                                                "-fshort-wchar",
                                                                "/EH",
                                                                "-fno-threadsafe-statics"};
    static constexpr std::array<std::string_view, 6> kMsvcRuntimes{"/MD", "/MDd", "/MT", "/MTd", "-MD", "-MT"};
    std::vector<std::string> out;
    for (std::size_t i = 0; i < flags.size(); ++i) {
        const auto& f = flags[i];
        // `-MD`/`-MF` are dependency files to GCC and Clang, not machine flags.
        const bool depfile = f == "-MD" || f == "-MMD" || f == "-MF" || f == "-MT" || f == "-MQ";
        if (std::ranges::contains(kMsvcRuntimes, f) && f.starts_with('/')) {
            out.push_back(f);
            continue;
        }
        if (depfile) {
            if (f != "-MD" && f != "-MMD") {
                ++i; // its file name
            }
            continue;
        }
        // Flags whose value is the next argument.
        if (f == "-target" || f == "--sysroot" || f == "-isysroot") {
            out.push_back(f);
            if (i + 1 < flags.size()) {
                out.push_back(flags[++i]);
            }
            continue;
        }
        if (std::ranges::any_of(kPrefixes, [&](std::string_view p) { return f.starts_with(p); })) {
            out.push_back(f);
        }
    }
    return out;
}

std::string identity(const Request& request, const std::vector<Module>& modules) {
    const auto& c = request.compiler;
    std::error_code ec;
    const auto program = std::filesystem::weakly_canonical(c.program, ec);
    std::string text =
        std::format("cx std-module 1\n{}\n{}\n{}\n{} {}\nc++{}\n", (ec ? c.program : program).generic_string(),
                    mtime(c.program), c.describe(), name(c.library), c.library_release, request.standard);
    for (const auto& f : identity_flags(request.flags)) {
        text += "flag " + f + "\n";
    }
    for (const auto& m : modules) {
        text += std::format("module {} {} {}\n", m.name, m.source.generic_string(), mtime(m.source));
    }
    return sha256_hex(text).substr(0, 16);
}

std::vector<std::string> compile_command(const Request& request, const Module& module, const path& bmi,
                                         const path& object, const std::vector<std::pair<std::string, path>>& earlier) {
    const auto& c = request.compiler;
    std::vector<std::string> argv{c.program.string(), standard_flag(c.kind, request.standard)};
    const auto relevant = identity_flags(request.flags);
    if (c.kind == Kind::Msvc) {
        argv.insert(argv.end(), {"/nologo", "/EHsc", "/c"});
        argv.insert(argv.end(), relevant.begin(), relevant.end());
        for (const auto& [name, file] : earlier) {
            argv.insert(argv.end(), {"/reference", std::format("{}={}", name, file.string())});
        }
        argv.insert(argv.end(),
                    {module.source.string(), "/ifcOutput", bmi.string(), std::format("/Fo{}", object.string())});
        return argv;
    }
    argv.emplace_back("-fPIC");
    argv.insert(argv.end(), relevant.begin(), relevant.end());
    for (const auto& dir : module.include_dirs) {
        argv.insert(argv.end(), {"-isystem", dir.string()});
    }
    if (c.kind == Kind::Gcc) {
        // The mapper names this module's BMI and the earlier ones (see ensure()).
        argv.insert(argv.end(), {"-fmodules-ts", std::format("-fmodule-mapper={}.map", object.string()), "-x", "c++",
                                 "-c", module.source.string(), "-o", object.string()});
        return argv;
    }
    // libc++'s sources use reserved module names and include headers in the module purview.
    argv.insert(argv.end(), {"-Wno-reserved-module-identifier", "-Wno-include-angled-in-module-purview"});
    for (const auto& [name, file] : earlier) {
        argv.push_back(std::format("-fmodule-file={}={}", name, file.string()));
    }
    argv.insert(argv.end(), {"-x", "c++-module", module.source.string(),
                             std::format("-fmodule-output={}", bmi.string()), "-c", "-o", object.string()});
    return argv;
}

std::string gcc_mapper(const std::vector<std::pair<std::string, path>>& bmis) {
    std::string out;
    for (const auto& [name, file] : bmis) {
        out += std::format("{} {}\n", name, file.generic_string());
    }
    return out;
}

std::map<std::string, std::string> parse_gcc_mapper(std::string_view text) {
    std::map<std::string, std::string> out;
    for (const auto part : std::views::split(text, '\n')) {
        std::string_view line{part.begin(), part.end()};
        if (line.ends_with('\r')) {
            line.remove_suffix(1);
        }
        const auto space = line.find(' ');
        if (line.empty() || line.front() == '#' || line.front() == '$' || space == std::string_view::npos) {
            continue;
        }
        out.emplace(line.substr(0, space), line.substr(space + 1));
    }
    return out;
}

namespace {

/** The words of a mapper request: separated by spaces, and in `'...'` with backslash escapes when needed. */
std::vector<std::string> mapper_words(std::string_view line) {
    std::vector<std::string> out;
    std::string word;
    bool in_word = false;
    bool quoted = false;
    for (std::size_t i = 0; i < line.size(); ++i) {
        const char c = line[i];
        if (!quoted && (c == ' ' || c == '\t')) {
            if (in_word) {
                out.push_back(std::exchange(word, {}));
                in_word = false;
            }
            continue;
        }
        in_word = true;
        if (c == '\'') {
            quoted = !quoted;
        } else if (quoted && c == '\\' && i + 1 < line.size()) {
            const char escaped = line[++i];
            unsigned code = 0;
            switch (escaped) {
            case 'n': word += '\n'; break;
            case 't': word += '\t'; break;
            case '_': word += ' '; break;
            case '\'':
            case '\\': word += escaped; break;
            default: {
                // One or two hexadecimal digits.
                const auto digits = line.substr(i, 2);
                const auto parsed = std::from_chars(digits.data(), digits.data() + digits.size(), code, 16);
                if (parsed.ec == std::errc{}) {
                    word += static_cast<char>(code);
                    i += static_cast<std::size_t>(parsed.ptr - digits.data()) - 1;
                } else {
                    word += escaped;
                }
            }
            }
        } else {
            word += c;
        }
    }
    if (in_word) {
        out.push_back(std::move(word));
    }
    return out;
}

/** One word of a mapper answer, quoted when it has other characters than libcody's plain ones. */
std::string mapper_word(std::string_view word) {
    const bool plain = !word.empty() && std::ranges::all_of(word, [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
               std::string_view{"-+_/%.:"}.contains(c);
    });
    if (plain) {
        return std::string{word};
    }
    std::string out = "'";
    for (const char c : word) {
        const auto byte = static_cast<unsigned char>(c);
        if (c == '\'' || c == '\\') {
            out += '\\';
            out += c;
        } else if (byte < 0x20 || byte == 0x7f) {
            out += std::format("\\{:02x}", static_cast<unsigned>(byte));
        } else {
            out += c;
        }
    }
    return out + "'";
}

} // namespace

std::string gcc_mapper_answer(std::string_view message, const std::map<std::string, std::string>& modules) {
    std::string out;
    for (const auto part : std::views::split(message, '\n')) {
        auto words = mapper_words(std::string_view{part.begin(), part.end()});
        if (!words.empty() && words.back() == ";") {
            words.pop_back();
        }
        std::string answer;
        const std::string_view request = words.empty() ? std::string_view{} : std::string_view{words.front()};
        if (request == "HELLO") {
            answer = "HELLO 1 cx";
        } else if (request == "MODULE-REPO") {
            answer = "PATHNAME ."; // relative BMIs are relative to the compiler's directory, CMake's build tree
        } else if ((request == "MODULE-EXPORT" || request == "MODULE-IMPORT") && words.size() >= 2) {
            const auto found = modules.find(words[1]);
            answer = found != modules.end() ? "PATHNAME " + mapper_word(found->second)
                                            : "ERROR 'no package of this build provides the module'";
        } else if (request == "MODULE-COMPILED") {
            answer = "OK";
        } else if (request == "INCLUDE-TRANSLATE") {
            answer = "BOOL FALSE"; // headers stay headers
        } else {
            answer = "ERROR 'unknown request'";
        }
        out += (out.empty() ? "" : " ;\n") + answer;
    }
    return (out.empty() ? std::string{"ERROR 'empty request'"} : out) + "\n";
}

Result<void> serve_gcc_mapper(const path& modmap, const std::vector<std::pair<std::string, std::string>>& prebuilt) {
    auto text = fs::read_file(modmap);
    if (!text) {
        return forward_error(text);
    }
    auto modules = parse_gcc_mapper(*text);
    for (const auto& [name, bmi] : prebuilt) {
        modules.emplace(name, bmi); // the build's own module of that name wins, as it's what CMake scanned
    }
    std::string message;
    std::string line;
    while (std::getline(std::cin, line)) {
        message += (message.empty() ? "" : "\n") + line;
        if (line.ends_with(" ;")) {
            continue; // more requests of the same message
        }
        std::print("{}", gcc_mapper_answer(message, modules));
        std::fflush(stdout);
        message.clear();
    }
    return {};
}

Result<path> cache_root() {
    return fs::cache_dir().transform([](const path& cache) { return cache / "std-modules"; });
}

Result<Built> ensure(const Request& request, const std::vector<Module>& modules) {
    auto root = cache_root();
    if (!root) {
        return forward_error(root);
    }
    Built built;
    built.identity = identity(request, modules);
    built.dir = *root / built.identity;
    const auto kind = request.compiler.kind;
    for (const auto& m : modules) {
        built.bmis.emplace_back(m.name, built.dir / (m.name + bmi_extension(kind)));
        built.objects.push_back(built.dir / (m.name + object_extension(kind)));
    }
    if (fs::exists(built.dir / kMarker)) {
        cache::touch(built.dir); // for `cx cache gc`
        return built;
    }
    if (auto made = fs::create_directories(built.dir); !made) {
        return forward_error(made);
    }
    term::status("Compiling", "std module ({}, C++{})", request.compiler.describe(), request.standard);
    // Each file is written under a temporary name and renamed: another cx may build the same
    // identity, and a later module's BMI records where the earlier ones are.
    std::vector<std::pair<std::string, path>> done;
    for (std::size_t i = 0; i < modules.size(); ++i) {
        const auto suffix = "." + random_suffix();
        const auto bmi = built.bmis[i].second;
        const auto object = built.objects[i];
        const path tmp_bmi = bmi.string() + suffix;
        const path tmp_object = object.string() + suffix;
        if (kind == Kind::Gcc) {
            auto mapped = done;
            mapped.emplace_back(modules[i].name, tmp_bmi);
            if (auto written = fs::write_file(tmp_object.string() + ".map", gcc_mapper(mapped)); !written) {
                return forward_error(written);
            }
        }
        const auto argv = compile_command(request, modules[i], tmp_bmi, tmp_object, done);
        if (term::verbose()) {
            term::status("Running", "`{}`", process::to_display(argv));
        }
        auto ran = process::run(argv, {.cwd = built.dir, .capture_stdout = true});
        (void)fs::remove_file(tmp_object.string() + ".map");
        if (!ran || !ran->ok()) {
            (void)fs::remove_file(tmp_bmi);
            (void)fs::remove_file(tmp_object);
            if (ran) {
                std::print(stderr, "{}", ran->stdout_text);
            }
            return fail("could not compile the standard library module `{}` from `{}` with {}{}", modules[i].name,
                        modules[i].source.string(), request.compiler.describe(),
                        ran ? std::format(" (exit code {})", ran->exit_code) : ": " + ran.error().message());
        }
        std::error_code ec;
        std::filesystem::rename(tmp_bmi, bmi, ec);
        if (!ec) {
            std::filesystem::rename(tmp_object, object, ec);
        }
        if (ec) {
            return fail("could not move the `{}` module into `{}`: {}", modules[i].name, built.dir.string(),
                        ec.message());
        }
        done.emplace_back(modules[i].name, bmi);
    }
    std::string marker = std::format("# Written by cx: the standard library modules of one compiler, standard and "
                                     "flags.\ncompiler = \"{}\"\nstandard = {}\n",
                                     request.compiler.describe(), request.standard);
    for (const auto& f : identity_flags(request.flags)) {
        marker += std::format("# flag: {}\n", f);
    }
    if (auto written = fs::write_file(built.dir / kMarker, marker); !written) {
        return forward_error(written);
    }
    cache::touch(built.dir);
    built.fresh = true;
    return built;
}

Result<Built> ensure_for(const path& cxx, int standard, const std::vector<std::string>& flags) {
    return probe(cxx, flags).and_then([&](const Compiler& compiler) {
        return check_supported(compiler)
            .and_then([&] { return find_sources(compiler, flags); })
            .and_then([&](const std::vector<Module>& modules) {
                return ensure({.compiler = compiler, .standard = standard, .flags = flags}, modules);
            });
    });
}

bool cmake_uses_cache(const Compiler& compiler, bool cross, [[maybe_unused]] const std::vector<path>& paths) {
    if (cross) {
        return false;
    }
    if (compiler.kind == Kind::Gcc) {
#ifdef _WIN32
        return false; // its paths have a drive's colon and backslashes, which nobody tested with GCC's mapper
#else
        return !paths.empty() && std::ranges::all_of(paths, [](const path& p) {
            // Characters that neither GCC's splitting nor the shell changes.
            return std::ranges::all_of(p.generic_string(), [](char c) {
                return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                       std::string_view{"-+_/.,@=~"}.contains(c);
            });
        });
#endif
    }
    return compiler.kind == Kind::Clang;
}

std::vector<std::string> cmake_args(const Request& request, const std::vector<Module>& modules,
                                    const std::optional<Built>& built, const path& cx_program) {
    const auto list = [](const auto& items, auto&& text) {
        std::string out;
        for (const auto& item : items) {
            out += (out.empty() ? "" : ";") + text(item);
        }
        return out;
    };
    std::vector<std::string> out{std::format("-DCX_STD_STANDARD={}", request.standard),
                                 std::format("-DCX_STD_IDENTITY={}", identity(request, modules))};
    if (built) {
        const bool mapper = request.compiler.kind == Kind::Gcc;
        out.push_back(std::format("-DCX_STD_MODULE={}", mapper ? "mapper" : "cached"));
        out.push_back("-DCX_STD_BMIS=" + list(built->bmis, [](const std::pair<std::string, path>& b) {
                          return std::format("{}={}", b.first, b.second.generic_string());
                      }));
        out.push_back("-DCX_STD_OBJECTS=" + list(built->objects, [](const path& p) { return p.generic_string(); }));
        if (!mapper) {
            return out;
        }
        out.push_back("-DCX_STD_MAPPER=" + cx_program.generic_string());
    }
    std::vector<path> base_dirs;
    std::vector<path> include_dirs;
    for (const auto& m : modules) {
        if (!std::ranges::contains(base_dirs, m.source.parent_path())) {
            base_dirs.push_back(m.source.parent_path());
        }
        for (const auto& d : m.include_dirs) {
            if (!std::ranges::contains(include_dirs, d)) {
                include_dirs.push_back(d);
            }
        }
    }
    if (!built) {
        out.emplace_back("-DCX_STD_MODULE=sources");
    }
    out.push_back("-DCX_STD_SOURCES=" + list(modules, [](const Module& m) { return m.source.generic_string(); }));
    out.push_back("-DCX_STD_BASE_DIRS=" + list(base_dirs, [](const path& p) { return p.generic_string(); }));
    out.push_back("-DCX_STD_INCLUDE_DIRS=" + list(include_dirs, [](const path& p) { return p.generic_string(); }));
    return out;
}

} // namespace cx::std_module

/**
 * @file build_script.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Compiling, running and stamping build scripts in C and C++, and reading their results.
 */
#include "cx/buildsys/build_script.hpp"

#include "cx/buildsys/build_lock.hpp"
#include "cx/buildsys/cmake_external.hpp"
#include "cx/buildsys/provision.hpp"
#include "cx/config/config.hpp"
#include "cx/formats/toml.hpp"
#include "cx/formats/toml_schema.hpp"
#include "cx/project/cfg.hpp"
#include "cx/project/layout.hpp"
#include "cx/support/fs.hpp"
#include "cx/support/process.hpp"
#include "cx/support/term.hpp"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <map>
#include <optional>
#include <print>
#include <ranges>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace cx::build_script {
namespace {

using std::filesystem::path;

// Plain C, so C and C++ scripts share it. Everything is `static`: a script is one file.
constexpr std::string_view kHeader = R"(/*
 * cx/build.h: helpers for cx build scripts (build.c, build.cpp), written by cx.
 *
 * Every cx_add_... call is collected, and the result file cx reads (CX_RESULT_FILE) is written
 * when the script exits normally. Paths are relative to the package's directory unless they are
 * absolute; the _out variants take paths relative to CX_OUT_DIR.
 */
#ifndef CX_BUILD_H
#define CX_BUILD_H

#if defined(_MSC_VER) && !defined(_CRT_SECURE_NO_WARNINGS)
#define _CRT_SECURE_NO_WARNINGS
#endif

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <direct.h>
#else
#include <sys/stat.h>
#endif

#if defined(__GNUC__) || defined(__clang__)
#define CX_BUILD_FN static __attribute__((unused))
#else
#define CX_BUILD_FN static
#endif

enum {
    CX_BUILD_SOURCES_,
    CX_BUILD_INCLUDE_DIRS_,
    CX_BUILD_DEFINES_,
    CX_BUILD_LINK_LIBRARIES_,
    CX_BUILD_PKG_CONFIG_,
    CX_BUILD_RERUN_IF_CHANGED_,
    CX_BUILD_RERUN_IF_ENV_CHANGED_,
    CX_BUILD_WARNINGS_,
    CX_BUILD_LISTS_
};

typedef struct {
    char **items;
    size_t count;
    size_t capacity;
} cx_build_list_;

static cx_build_list_ cx_build_lists_[CX_BUILD_LISTS_];
static int cx_build_registered_ = 0;

/* The value of an environment variable, or "" when it isn't set. */
CX_BUILD_FN const char *cx_env(const char *name) {
    const char *value = getenv(name);
    return value != NULL ? value : "";
}

/* Whether a feature of the package is enabled: cx_feature("simd") reads CX_FEATURE_SIMD. */
CX_BUILD_FN int cx_feature(const char *feature) {
    char name[256] = "CX_FEATURE_";
    size_t n = strlen(name);
    for (; *feature != '\0' && n + 1 < sizeof name; ++feature) {
        const char c = *feature;
        name[n++] = (c == '-' || c == '+') ? '_' : (char)toupper((unsigned char)c);
    }
    name[n] = '\0';
    return getenv(name) != NULL;
}

/* The target's cfg values: "linux", "x86_64", "gnu", "unix", ... ("" when there is none). */
CX_BUILD_FN const char *cx_target_os(void) { return cx_env("CX_TARGET_OS"); }
CX_BUILD_FN const char *cx_target_arch(void) { return cx_env("CX_TARGET_ARCH"); }
CX_BUILD_FN const char *cx_target_env(void) { return cx_env("CX_TARGET_ENV"); }
CX_BUILD_FN const char *cx_target_family(void) { return cx_env("CX_TARGET_FAMILY"); }

static void cx_build_write_(void) {
    static const char *const keys[CX_BUILD_LISTS_] = {"sources",          "include-dirs",
                                                      "defines",          "link-libraries",
                                                      "pkg-config",       "rerun-if-changed",
                                                      "rerun-if-env-changed", "warnings"};
    const char *file = getenv("CX_RESULT_FILE");
    FILE *out;
    size_t list;
    if (file == NULL || *file == '\0' || (out = fopen(file, "w")) == NULL) {
        return;
    }
    for (list = 0; list < CX_BUILD_LISTS_; ++list) {
        size_t i;
        if (cx_build_lists_[list].count == 0) {
            continue;
        }
        fprintf(out, "%s = [\n", keys[list]);
        for (i = 0; i < cx_build_lists_[list].count; ++i) {
            const unsigned char *c = (const unsigned char *)cx_build_lists_[list].items[i];
            fputs("    \"", out);
            for (; *c != '\0'; ++c) {
                if (*c == '"' || *c == '\\') {
                    fputc('\\', out);
                    fputc(*c, out);
                } else if (*c == '\n') {
                    fputs("\\n", out);
                } else if (*c == '\t') {
                    fputs("\\t", out);
                } else if (*c < 0x20 || *c == 0x7f) {
                    fprintf(out, "\\u%04x", (unsigned)*c);
                } else {
                    fputc(*c, out);
                }
            }
            fputs("\",\n", out);
        }
        fputs("]\n", out);
    }
    fclose(out);
}

static void cx_build_add_(int list, const char *prefix, const char *text) {
    cx_build_list_ *l = &cx_build_lists_[list];
    char *item;
    if (!cx_build_registered_) {
        atexit(cx_build_write_);
        cx_build_registered_ = 1;
    }
    if (l->count == l->capacity) {
        const size_t capacity = l->capacity == 0 ? 8 : l->capacity * 2;
        char **items = (char **)realloc(l->items, capacity * sizeof(char *));
        if (items == NULL) {
            return;
        }
        l->items = items;
        l->capacity = capacity;
    }
    item = (char *)malloc(strlen(prefix) + strlen(text) + 1);
    if (item == NULL) {
        return;
    }
    strcpy(item, prefix);
    strcat(item, text);
    l->items[l->count++] = item;
}

static void cx_build_add_out_(int list, const char *relative) {
    char prefix[4096];
    snprintf(prefix, sizeof prefix, "%s%s", cx_env("CX_OUT_DIR"), *relative != '\0' ? "/" : "");
    cx_build_add_(list, prefix, relative);
}

/* Library sources: a file of the package, or one the script wrote below CX_OUT_DIR. */
CX_BUILD_FN void cx_add_source(const char *path) { cx_build_add_(CX_BUILD_SOURCES_, "", path); }
CX_BUILD_FN void cx_add_out_source(const char *relative) { cx_build_add_out_(CX_BUILD_SOURCES_, relative); }
/* Include directories, passed on to the package's users; cx_add_out_include_dir("") is CX_OUT_DIR. */
CX_BUILD_FN void cx_add_include_dir(const char *path) { cx_build_add_(CX_BUILD_INCLUDE_DIRS_, "", path); }
CX_BUILD_FN void cx_add_out_include_dir(const char *relative) {
    cx_build_add_out_(CX_BUILD_INCLUDE_DIRS_, relative);
}
/* A define for the package's own sources: "HAVE_ZLIB" or "LEVEL=3". */
CX_BUILD_FN void cx_add_define(const char *define) { cx_build_add_(CX_BUILD_DEFINES_, "", define); }
/* A system library by name: "m", "pthread", "z". */
CX_BUILD_FN void cx_link_library(const char *name) { cx_build_add_(CX_BUILD_LINK_LIBRARIES_, "", name); }
/* A pkg-config module cx looks up: "zlib" or "libpng >= 1.6". */
CX_BUILD_FN void cx_pkg_config(const char *module) { cx_build_add_(CX_BUILD_PKG_CONFIG_, "", module); }
/* Run the script again when this file or directory changes (otherwise: any file of the package). */
CX_BUILD_FN void cx_rerun_if_changed(const char *path) { cx_build_add_(CX_BUILD_RERUN_IF_CHANGED_, "", path); }
/* Run the script again when this variable changes; cx passes it to the script from then on. */
CX_BUILD_FN void cx_rerun_if_env_changed(const char *name) {
    cx_build_add_(CX_BUILD_RERUN_IF_ENV_CHANGED_, "", name);
}
/* A warning cx prints when the script has run. */
CX_BUILD_FN void cx_warning(const char *message) { cx_build_add_(CX_BUILD_WARNINGS_, "", message); }

/* Writes `text` to `relative` below CX_OUT_DIR, creating directories, and only when it differs,
   so a rerun doesn't rebuild what didn't change. Returns 0, or -1 when it can't be written. */
CX_BUILD_FN int cx_write_out(const char *relative, const char *text) {
    char file[4096];
    size_t i;
    size_t size = strlen(text);
    FILE *f;
    snprintf(file, sizeof file, "%s/%s", cx_env("CX_OUT_DIR"), relative);
    for (i = strlen(cx_env("CX_OUT_DIR")) + 1; file[i] != '\0'; ++i) {
        if (file[i] == '/' || file[i] == '\\') {
            const char c = file[i];
            file[i] = '\0';
#ifdef _WIN32
            _mkdir(file);
#else
            mkdir(file, 0777);
#endif
            file[i] = c;
        }
    }
    f = fopen(file, "rb");
    if (f != NULL) {
        char *old = (char *)malloc(size + 1);
        const size_t read = old != NULL ? fread(old, 1, size + 1, f) : 0;
        const int same = old != NULL && read == size && memcmp(old, text, size) == 0;
        free(old);
        fclose(f);
        if (same) {
            return 0;
        }
    }
    f = fopen(file, "wb");
    if (f == NULL) {
        return -1;
    }
    if (fwrite(text, 1, size, f) != size) {
        fclose(f);
        return -1;
    }
    return fclose(f) == 0 ? 0 : -1;
}

#endif
)";

std::string upper(std::string_view text) {
    std::string out{text};
    std::ranges::transform(out, out.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    return out;
}

std::optional<std::string> environment(const char* name) {
    const char* value = std::getenv(name);
    return value != nullptr ? std::optional<std::string>{value} : std::nullopt;
}

/// Whether `file` is `dir` or below it, both normalized.
bool inside(const path& file, const path& dir) {
    const auto relative = file.lexically_normal().lexically_relative(dir.lexically_normal());
    return !relative.empty() && relative.begin()->string() != "..";
}

bool is_identifier_start(char c) { return std::isalpha(static_cast<unsigned char>(c)) != 0 || c == '_'; }

bool valid_define(std::string_view define) {
    const auto name = define.substr(0, define.find('='));
    return !name.empty() && is_identifier_start(name.front()) && std::ranges::all_of(name, [](char c) {
        return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_';
    });
}

std::string content_hash(const path& file) {
    auto text = fs::read_file(file);
    return text ? fs::hex(fs::fnv1a(*text)) : std::string{"missing"};
}

/// Paths, sizes and modification times of the files below `dir` (not `target/`, `.git/` or the
/// `compile_commands.json` link cx keeps at a project's root). Only ever compared on this machine.
std::string listing_hash(const path& dir) {
    auto files = fs::list_files(dir, true);
    if (!files) {
        return "missing";
    }
    std::vector<std::string> lines;
    for (const auto& file : *files) {
        const auto relative = file.lexically_relative(dir).generic_string();
        if (relative.starts_with("target/") || relative.starts_with(".git/") || relative == "compile_commands.json") {
            continue;
        }
        std::error_code ec;
        const auto size = std::filesystem::file_size(file, ec);
        const auto time = std::filesystem::last_write_time(file, ec);
        lines.push_back(std::format("{} {} {}", relative, ec ? 0 : size, ec ? 0 : time.time_since_epoch().count()));
    }
    std::ranges::sort(lines);
    std::string text;
    for (const auto& line : lines) {
        text += line + "\n";
    }
    return fs::hex(fs::fnv1a(text));
}

std::string input_hash(const path& p) { return fs::is_directory(p) ? listing_hash(p) : content_hash(p); }

using Env = std::vector<std::pair<std::string, std::string>>;

/// Everything a package's script run depends on.
struct Job {
    std::string name;
    Manifest& manifest;
    std::vector<std::string> features;
    path script;
    path dir;
};

/// The settings a result adds, with its pkg-config modules looked up.
Result<ScriptSettings> settings_of(const Job& job, const Output& output, const path& result_file) {
    ScriptSettings s{.script = job.script, .result = result_file, .sources = output.sources};
    s.defines = output.defines;
    s.link_libraries = output.link_libraries;
    for (const auto& dir : output.include_dirs) {
        s.include_dirs.push_back(dir.generic_string());
    }
    if (output.pkg_config.empty()) {
        return s;
    }
    auto tool = provision::locate(provision::Tool::PkgConfig);
    if (!tool) {
        return forward_error(tool);
    }
    if (!*tool) {
        return fail_kind(ErrorKind::Build,
                         "the build script of `{}` asks for the pkg-config module{} `{}`, but pkg-config isn't "
                         "installed; install pkg-config (or pkgconf)",
                         job.name, output.pkg_config.size() == 1 ? "" : "s", output.pkg_config.front());
    }
    const auto query = [&](std::string_view what) -> Result<std::string> {
        std::vector<std::string> argv{(*tool)->program.string(), std::string{what}};
        argv.insert(argv.end(), output.pkg_config.begin(), output.pkg_config.end());
        return process::run(argv, {.capture_stdout = true}).and_then([&](const process::Output& r) {
            return r.ok() ? Result<std::string>{r.stdout_text}
                          : fail_kind(ErrorKind::Build,
                                      "pkg-config can't find `{}`, which the build script of `{}` asks for; "
                                      "install its development package, or set `PKG_CONFIG_PATH`",
                                      output.pkg_config.front(), job.name);
        });
    };
    return query("--cflags").and_then([&](const std::string& cflags) {
        return query("--libs").transform([&](const std::string& libs) {
            auto flags = split_pkg_config(cflags, libs);
            s.include_dirs.insert(s.include_dirs.end(), flags.include_dirs.begin(), flags.include_dirs.end());
            s.defines.insert(s.defines.end(), flags.defines.begin(), flags.defines.end());
            s.flags = std::move(flags.flags);
            s.link_libraries.insert(s.link_libraries.end(), flags.link_libraries.begin(), flags.link_libraries.end());
            s.link_flags = std::move(flags.link_flags);
            return std::move(s);
        });
    });
}

class Runner {
public:
    Runner(const Options& options, const Toolchain& host) : options_(options), host_(host) {}

    Result<void> run(Job& job) {
        const auto out_dir = job.dir / "out";
        const auto result_file = job.dir / "result.toml";
        return compile(job)
            .and_then([&](const std::string& program_key) -> Result<Output> {
                auto previous = read_result(job, result_file, out_dir, false);
                const auto passed =
                    passed_variables(previous ? previous->rerun_if_env_changed : std::vector<std::string>{});
                const auto base_env = script_env(job, out_dir, result_file);
                const auto stamp_file = job.dir / "run.stamp";
                if (previous &&
                    fs::read_file(stamp_file).value_or("") == run_key(job, program_key, base_env, passed, *previous)) {
                    return std::move(*previous);
                }
                return execute(job, base_env, passed, result_file, out_dir)
                    .and_then([&](Output output) -> Result<Output> {
                        // Variables it names that cx has but didn't pass: run it again with them.
                        const auto wanted = passed_variables(output.rerun_if_env_changed);
                        if (wanted != passed) {
                            auto again = execute(job, base_env, wanted, result_file, out_dir);
                            if (!again) {
                                return forward_error(again);
                            }
                            output = std::move(*again);
                        }
                        for (const auto& warning : output.warnings) {
                            term::warn(std::format("build script of `{}`: {}", job.name, warning));
                        }
                        const auto final_passed = passed_variables(output.rerun_if_env_changed);
                        return fs::write_file(stamp_file, run_key(job, program_key, base_env, final_passed, output))
                            .transform([&] { return std::move(output); });
                    });
            })
            .and_then([&](const Output& output) { return settings_of(job, output, result_file); })
            .transform([&](ScriptSettings settings) { apply(job.manifest, std::move(settings)); });
    }

    /// The program's key (its compile stamp), compiling it first when the stamp is out of date.
    Result<std::string> compile(const Job& job) {
        const bool cxx = job.script.extension() != ".c";
        const auto& compiler = cxx ? host_.cxx : host_.cc;
        if (!compiler) {
            return fail_kind(ErrorKind::Build,
                             "no {} compiler for the build script `{}` of `{}`; install one, or name it with `{}`",
                             cxx ? "C++" : "C", job.script.filename().string(), job.name, cxx ? "CXX" : "CC");
        }
        const auto& m = job.manifest;
        const int standard =
            cxx ? (m.language == Language::Cxx ? m.standard : 17) : (m.language == Language::C ? m.standard : 11);
#ifdef _WIN32
        const auto program = job.dir / "build-script.exe";
#else
        const auto program = job.dir / "build-script";
#endif
        const auto depfile = job.dir / "build-script.d";
        const auto include_dir = options_.output_dir / kDir / "include";
        const auto argv = compile_command(*compiler, job.script, program, include_dir, depfile, standard);
        const auto stamp_file = job.dir / "compile.stamp";
        const auto stamp = [&](const std::vector<path>& files) {
            std::string text = "command " + process::to_display(argv) + "\n";
            for (const auto& f : files) {
                text += std::format("file {} {}\n", content_hash(f), f.generic_string());
            }
            return text;
        };
        // Up to date: the same command, and every file it read unchanged.
        if (auto old = fs::read_file(stamp_file); old && fs::is_regular_file(program)) {
            std::vector<path> files;
            bool same_command = false;
            for (const auto line : std::views::split(std::string_view{*old}, '\n')) {
                const std::string_view text{line.begin(), line.end()};
                if (text.starts_with("command ")) {
                    same_command = text.substr(8) == process::to_display(argv);
                } else if (text.starts_with("file ")) {
                    const auto space = text.find(' ', 5);
                    if (space != std::string_view::npos) {
                        files.emplace_back(std::string{text.substr(space + 1)});
                    }
                }
            }
            if (same_command && stamp(files) == *old) {
                return *old;
            }
        }
        term::status("Compiling", "`{}` of {} v{}", job.script.filename().string(), job.name, m.version);
        std::string output;
        return fs::create_directories(job.dir)
            .and_then([&] { return fs::write_if_changed(include_dir / "cx" / "build.h", kHeader); })
            .and_then([&](bool) {
                return process::run(argv,
                                    {.cwd = job.dir, .on_output = [&](std::string_view text) { output += text; }});
            })
            .and_then([&](const process::Output& result) -> Result<std::string> {
                if (!result.ok()) {
                    return fail_kind(ErrorKind::Build, "could not compile the build script `{}` of `{}`:\n{}",
                                     job.script.string(), job.name, output);
                }
                std::vector<path> files{job.script, include_dir / "cx" / "build.h"};
                if (auto deps = fs::read_file(depfile)) {
                    for (auto& f : parse_depfile(*deps)) {
                        if (!f.is_absolute()) {
                            f = job.dir / f;
                        }
                        f = f.lexically_normal();
                        if (!std::ranges::contains(files, f)) {
                            files.push_back(std::move(f));
                        }
                    }
                }
                auto text = stamp(files);
                return fs::write_file(stamp_file, text).transform([&] { return text; });
            });
    }

private:
    const Options& options_;
    const Toolchain& host_;

    /// The variables among `names` that cx's environment has, with their values.
    static Env passed_variables(const std::vector<std::string>& names) {
        Env out;
        for (const auto& name : names) {
            if (auto value = environment(name.c_str()); value && !name.starts_with("CX_")) {
                out.emplace_back(name, *value);
            }
        }
        std::ranges::sort(out);
        out.erase(std::unique(out.begin(), out.end()), out.end());
        return out;
    }

    /// The documented variables: what the stamp compares (not PATH or the locale).
    Env script_env(const Job& job, const path& out_dir, const path& result_file) const {
        const auto& m = job.manifest;
        const auto& t = options_.toolchain;
        const auto platform = t.triple ? cfg::from_triple(*t.triple) : cfg::host();
        Env env{
            {"CX_OUT_DIR", out_dir.string()},      {"CX_RESULT_FILE", result_file.string()},
            {"CX_MANIFEST_DIR", m.root.string()},  {"CX_PACKAGE_NAME", job.name},
            {"CX_PACKAGE_VERSION", m.version},     {"CX_PROFILE", options_.profile},
            {"CX_TARGET_ARCH", platform.arch},     {"CX_TARGET_OS", platform.os},
            {"CX_TARGET_ENV", platform.env},       {"CX_TARGET_FAMILY", platform.family},
            {"CX_TARGET_VENDOR", platform.vendor},
        };
        if (t.triple) {
            env.emplace_back("CX_TARGET", *t.triple);
        }
        const auto cc = t.cc ? t.cc : default_c_compiler();
        const auto cxx = t.cxx ? t.cxx : default_cxx_compiler();
        if (cc) {
            env.emplace_back("CX_CC", cc->string());
        }
        if (cxx) {
            env.emplace_back("CX_CXX", cxx->string());
        }
        std::string features;
        for (const auto& f : job.features) {
            env.emplace_back(feature_variable(f), "1");
            features += (features.empty() ? "" : ",") + f;
        }
        env.emplace_back("CX_FEATURES", features);
        const auto home = job.dir / "home";
        const auto tmp = job.dir / "tmp";
#ifdef _WIN32
        env.emplace_back("USERPROFILE", home.string());
        env.emplace_back("TMP", tmp.string());
        env.emplace_back("TEMP", tmp.string());
#else
        env.emplace_back("TMPDIR", tmp.string());
#endif
        env.emplace_back("HOME", home.string());
        std::ranges::sort(env);
        return env;
    }

    /// What decides whether the script runs again.
    static std::string run_key(const Job& job, const std::string& program_key, const Env& env, const Env& passed,
                               const Output& previous) {
        std::string text = std::format("program {}\nmanifest {}\n", fs::hex(fs::fnv1a(program_key)),
                                       content_hash(job.manifest.manifest_path()));
        for (const auto& [name, value] : env) {
            text += std::format("env {}={}\n", name, value);
        }
        for (const auto& name : previous.rerun_if_env_changed) {
            const auto value = std::ranges::find(passed, name, &Env::value_type::first);
            text += std::format("env-changed {}{}\n", name, value != passed.end() ? "=" + value->second : "");
        }
        if (previous.rerun_if_changed.empty()) {
            text += std::format("package {}\n", listing_hash(job.manifest.root));
        }
        for (const auto& file : previous.rerun_if_changed) {
            text += std::format("file {} {}\n", input_hash(file), file.generic_string());
        }
        return text;
    }

    /// Runs the script once with a clean environment: the documented variables, `passed`, PATH and the locale.
    Result<Output> execute(const Job& job, const Env& base, const Env& passed, const path& result_file,
                           const path& out_dir) {
#ifdef _WIN32
        const auto program = job.dir / "build-script.exe";
#else
        const auto program = job.dir / "build-script";
#endif
        Env env = passed;
        env.insert(env.end(), base.begin(), base.end());
        for (const char* name : {"PATH", "LANG", "LANGUAGE", "LC_ALL", "LC_CTYPE", "LC_MESSAGES", "LC_COLLATE",
                                 "LC_NUMERIC", "LC_TIME", "LC_MONETARY", kBuildLockVariable.data()
#ifdef _WIN32
                                 ,
                                 "SystemRoot", "SystemDrive", "windir", "ComSpec", "PATHEXT"
#endif
             }) {
            if (auto value = environment(name)) {
                env.emplace_back(name, *value);
            }
        }
        term::status("Running", "`{}` of {} v{}", job.script.filename().string(), job.name, job.manifest.version);
        std::string output;
        auto prepared = fs::remove_all(job.dir / "home")
                            .and_then([&](std::uintmax_t) { return fs::remove_all(job.dir / "tmp"); })
                            .and_then([&](std::uintmax_t) { return fs::create_directories(job.dir / "home"); })
                            .and_then([&] { return fs::create_directories(job.dir / "tmp"); })
                            .and_then([&] { return fs::create_directories(out_dir); });
        if (fs::exists(result_file)) {
            prepared = std::move(prepared).and_then([&] { return fs::remove_file(result_file); });
        }
        return std::move(prepared)
            .and_then([&] {
                return process::run({program.string()}, {.cwd = job.manifest.root,
                                                         .on_output = [&](std::string_view text) { output += text; },
                                                         .env = env,
                                                         .clear_env = true});
            })
            .and_then([&](const process::Output& result) -> Result<Output> {
                if (!result.ok()) {
                    return fail_kind(ErrorKind::Build, "the build script `{}` of `{}` failed (exit code {}){}{}",
                                     job.script.string(), job.name, result.exit_code, output.empty() ? "" : ":\n",
                                     output);
                }
                if (term::verbose() && !output.empty()) {
                    std::print(stderr, "{}", output);
                }
                if (!fs::exists(result_file)) {
                    return Output{};
                }
                return read_result(job, result_file, out_dir, true);
            });
    }

    static Result<Output> read_result(const Job& job, const path& result_file, const path& out_dir, bool required) {
        auto text = fs::read_file(result_file);
        if (!text) {
            return required ? Result<Output>{std::unexpected(text.error())} : fail("no result yet");
        }
        return parse_output(*text, job.manifest.root, out_dir, result_file.string())
            .transform_error(context(
                std::format("the build script `{}` of `{}` wrote a wrong result", job.script.string(), job.name)))
            .transform_error(with_kind(ErrorKind::Build));
    }
};

/// The packages with a script, dependencies first, the root package (if it isn't a workspace) last.
std::vector<Job> jobs(Resolution& resolution, const path& output_dir) {
    std::vector<Job> out;
    const auto add = [&](const std::string& name, Manifest& manifest, const std::vector<std::string>& features) {
        if (auto script = manifest.build_script_file()) {
            out.push_back({.name = name,
                           .manifest = manifest,
                           .features = features,
                           .script = std::move(*script),
                           .dir = output_dir / kDir / name});
        }
    };
    for (auto& pkg : resolution.packages) {
        if (pkg.kind == ResolvedPackage::Kind::Native && pkg.manifest) {
            add(pkg.name, *pkg.manifest, pkg.features);
        }
    }
    if (!resolution.root.is_workspace_resolution()) {
        add(resolution.root.name, resolution.root, resolution.root_features);
    }
    return out;
}

} // namespace

Result<Output> parse_output(std::string_view text, const path& package_root, const path& out_dir,
                            std::string_view where) {
    using toml_schema::Kind;
    auto table = toml::parse(text, where);
    if (!table) {
        return forward_error(table);
    }
    auto view = toml_schema::TableView::validate(*table, "",
                                                 {{"sources", Kind::StringArray},
                                                  {"include-dirs", Kind::StringArray},
                                                  {"defines", Kind::StringArray},
                                                  {"link-libraries", Kind::StringArray},
                                                  {"pkg-config", Kind::StringArray},
                                                  {"rerun-if-changed", Kind::StringArray},
                                                  {"rerun-if-env-changed", Kind::StringArray},
                                                  {"warnings", Kind::StringArray}},
                                                 "build script result", where);
    if (!view) {
        return forward_error(view);
    }
    Output out;
    // Relative to the package, and inside it or CX_OUT_DIR.
    const auto paths = [&](std::string_view key, std::vector<path>& into) -> Result<void> {
        for (const auto& entry : view->strings(key)) {
            if (entry.empty()) {
                return fail("`{}` has an empty path", key);
            }
            auto p = path{entry}.is_absolute() ? path{entry} : package_root / entry;
            p = p.lexically_normal();
            if (!inside(p, package_root) && !inside(p, out_dir)) {
                return fail("`{}` names `{}`, which is outside the package and `CX_OUT_DIR`; write the file below "
                            "`CX_OUT_DIR` instead",
                            key, entry);
            }
            into.push_back(std::move(p));
        }
        return {};
    };
    auto checked =
        paths("sources", out.sources).and_then([&] { return paths("include-dirs", out.include_dirs); }).and_then([&] {
            return paths("rerun-if-changed", out.rerun_if_changed);
        });
    if (!checked) {
        return forward_error(checked);
    }
    for (const auto& source : out.sources) {
        if (!is_source_file(source)) {
            return fail("`sources` names `{}`, which isn't a C, C++, CUDA or HIP source file", source.string());
        }
    }
    out.defines = view->strings("defines");
    for (const auto& define : out.defines) {
        if (!valid_define(define)) {
            return fail("`defines` has `{}`, which isn't `NAME` or `NAME=VALUE`", define);
        }
    }
    out.link_libraries = view->strings("link-libraries");
    for (const auto& lib : out.link_libraries) {
        if (lib.empty() || lib.find_first_of("/\\ ") != std::string::npos || lib.starts_with('-')) {
            return fail("`link-libraries` has `{}`, which isn't a library name such as \"z\"", lib);
        }
    }
    out.pkg_config = view->strings("pkg-config");
    out.rerun_if_env_changed = view->strings("rerun-if-env-changed");
    for (const auto& name : out.rerun_if_env_changed) {
        if (name.empty() || name.find('=') != std::string::npos) {
            return fail("`rerun-if-env-changed` has `{}`, which isn't a variable name", name);
        }
    }
    out.warnings = view->strings("warnings");
    return out;
}

std::vector<path> parse_depfile(std::string_view text) {
    std::vector<path> out;
    const auto colon = text.find(": ");
    if (colon == std::string_view::npos) {
        return out;
    }
    std::string current;
    const auto flush = [&] {
        if (!current.empty()) {
            out.emplace_back(current);
            current.clear();
        }
    };
    for (std::size_t i = colon + 2; i < text.size(); ++i) {
        const char c = text[i];
        if (c == '\\' && i + 1 < text.size() && (text[i + 1] == '\n' || text[i + 1] == '\r')) {
            flush();
            ++i;
        } else if (c == '\\' && i + 1 < text.size() && text[i + 1] == ' ') {
            current += ' ';
            ++i;
        } else if (c == '$' && i + 1 < text.size() && text[i + 1] == '$') {
            current += '$';
            ++i;
        } else if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
            flush();
        } else {
            current += c;
        }
    }
    flush();
    return out;
}

bool msvc_style(const path& compiler) {
    auto stem = compiler.stem().string();
    std::ranges::transform(stem, stem.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return stem == "cl" || stem == "clang-cl";
}

std::vector<std::string> compile_command(const path& compiler, const path& script, const path& program,
                                         const path& include_dir, const path& depfile, int standard) {
    const bool cxx = script.extension() != ".c";
    if (msvc_style(compiler)) {
        std::vector<std::string> argv{compiler.string(), "/nologo", "/EHsc"};
        if (cxx) {
            argv.push_back(standard <= 14   ? "/std:c++14"
                           : standard <= 17 ? "/std:c++17"
                           : standard <= 20 ? "/std:c++20"
                                            : "/std:c++latest");
        } else if (standard >= 11) {
            argv.push_back(standard >= 17 ? "/std:c17" : "/std:c11");
        }
        argv.push_back("/I" + include_dir.string());
        argv.push_back(script.string());
        argv.push_back("/Fe:" + program.string());
        argv.push_back("/Fo:" + (program.parent_path() / "").string());
        return argv;
    }
    return {compiler.string(),
            std::format("-std={}{}", cxx ? "c++" : "c", standard),
            "-I" + include_dir.string(),
            "-MD",
            "-MF",
            depfile.string(),
            "-o",
            program.string(),
            script.string()};
}

PkgConfigFlags split_pkg_config(std::string_view cflags, std::string_view libs) {
    PkgConfigFlags out;
    const auto c = cmake_external::split_fragment(cflags);
    for (std::size_t i = 0; i < c.size(); ++i) {
        const auto& token = c[i];
        if (token.starts_with("-I") && token.size() > 2) {
            out.include_dirs.push_back(token.substr(2));
        } else if (token == "-isystem" && i + 1 < c.size()) {
            out.include_dirs.push_back(c[++i]);
        } else if (token.starts_with("-D") && token.size() > 2) {
            out.defines.push_back(token.substr(2));
        } else {
            out.flags.push_back(token);
        }
    }
    const auto l = cmake_external::split_fragment(libs);
    for (std::size_t i = 0; i < l.size(); ++i) {
        const auto& token = l[i];
        if (token.starts_with("-l") && token.size() > 2) {
            out.link_libraries.push_back(token.substr(2));
        } else if (token == "-framework" && i + 1 < l.size()) {
            out.link_flags.push_back(token);
            out.link_flags.push_back(l[++i]);
        } else {
            out.link_flags.push_back(token);
        }
    }
    return out;
}

std::string_view header() { return kHeader; }

std::string feature_variable(std::string_view feature) {
    auto name = "CX_FEATURE_" + upper(feature);
    std::ranges::replace(name, '-', '_');
    std::ranges::replace(name, '+', '_');
    std::ranges::replace(name, '/', '_'); // an optional scoped dependency
    return name;
}

void apply(Manifest& manifest, ScriptSettings settings) {
    auto& b = manifest.build;
    const auto append = [](std::vector<std::string>& to, const std::vector<std::string>& from) {
        to.insert(to.end(), from.begin(), from.end());
    };
    append(b.defines, settings.defines);
    append(b.flags, settings.flags);
    append(b.include_dirs, settings.include_dirs);
    append(b.link_libraries, settings.link_libraries);
    append(b.link_flags, settings.link_flags);
    manifest.script = std::move(settings);
}

Result<std::size_t> run(Resolution& resolution, const Options& options) {
    auto pending = jobs(resolution, options.output_dir);
    if (pending.empty()) {
        return 0;
    }
    // Scripts run on the build machine: with `--target`, they're compiled with the host's compilers.
    Toolchain host = options.toolchain;
    if (options.toolchain.triple) {
        auto resolved = resolve_toolchain(resolution.root, config::current(), std::nullopt);
        if (!resolved) {
            return forward_error(resolved);
        }
        host = std::move(*resolved);
    }
    if (!host.cc) {
        host.cc = default_c_compiler();
    }
    if (!host.cxx) {
        host.cxx = default_cxx_compiler();
    }
    Runner runner{options, host};
    for (auto& job : pending) {
        if (auto ran = runner.run(job); !ran) {
            return forward_error(ran);
        }
    }
    return pending.size();
}

void apply_stored(Resolution& resolution, const path& output_dir) {
    for (auto& job : jobs(resolution, output_dir)) {
        const auto result_file = job.dir / "result.toml";
        auto text = fs::read_file(result_file);
        if (!text) {
            continue;
        }
        auto output = parse_output(*text, job.manifest.root, job.dir / "out", result_file.string());
        if (!output) {
            continue;
        }
        if (auto settings = settings_of(job, *output, result_file)) {
            apply(job.manifest, std::move(*settings));
        }
    }
}

} // namespace cx::build_script

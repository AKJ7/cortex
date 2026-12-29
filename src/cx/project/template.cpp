/**
 * @file template.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Reading, fetching and rendering project templates.
 */
#include "cx/project/template.hpp"

#include "cx/fetch/git.hpp"
#include "cx/formats/toml.hpp"
#include "cx/formats/toml_schema.hpp"
#include "cx/support/fs.hpp"
#include "cx/support/version.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <format>
#include <set>
#include <system_error>
#include <utility>

namespace cx::templates {
namespace {

using toml_schema::Kind;
using toml_schema::TableView;

/// "https://host/acme/cx-templates.git" -> "cx-templates": the repository's cache name.
std::string repository_name(std::string_view url) {
    auto end = url.find_last_not_of('/');
    auto trimmed = url.substr(0, end == std::string_view::npos ? 0 : end + 1);
    if (trimmed.ends_with(".git")) {
        trimmed.remove_suffix(4);
    }
    const auto slash = trimmed.find_last_of("/:");
    std::string name{slash == std::string_view::npos ? trimmed : trimmed.substr(slash + 1)};
    std::erase_if(name, [](char c) { return !std::isalnum(static_cast<unsigned char>(c)) && c != '-' && c != '_'; });
    return "template-" + (name.empty() ? std::string{"repo"} : name);
}

} // namespace

Result<Template> parse(std::string_view text, const std::filesystem::path& dir) {
    const auto where = (dir / kTemplateFile).string();
    return toml::parse(text, where).and_then([&](const toml::Table& doc) -> Result<Template> {
        auto top =
            TableView::validate(doc, "", {{"template", Kind::Table}, {"placeholders", Kind::Table}}, "template", where);
        if (!top) {
            return forward_error(top);
        }
        Template out{.dir = dir, .description = {}, .exclude = {}, .placeholders = {}};
        if (const auto* table = top->table("template")) {
            auto view = TableView::validate(
                *table, "template", {{"description", Kind::String}, {"exclude", Kind::StringArray}}, "template", where);
            if (!view) {
                return forward_error(view);
            }
            out.description = view->string("description").value_or("");
            out.exclude = view->strings("exclude");
        }
        static const std::set<std::string, std::less<>> kBuiltins{"name", "id", "authors", "year"};
        if (const auto* table = top->table("placeholders")) {
            for (const auto& [name, value] : *table) {
                const auto context = "placeholders." + name;
                if (!is_valid_name(name)) {
                    return toml::fail_at_key(value, "not a valid name",
                                             "in `{}`: invalid placeholder name `{}`: use letters, digits, `-` and `_`",
                                             where, name);
                }
                if (kBuiltins.contains(name)) {
                    return toml::fail_at_key(value, "a built-in name",
                                             "in `{}`: `{}` is built in; choose another name for `[{}]`", where, name,
                                             context);
                }
                if (!value.is_table()) {
                    return toml::fail_at(value, "expected a table",
                                         "in `{}`: `{}` must be a table, e.g. `[{}]` with `prompt` and `default`",
                                         where, context, context);
                }
                auto view =
                    TableView::validate(value.as_table(), context,
                                        {{"prompt", Kind::String}, {"default", Kind::String}}, "template", where);
                if (!view) {
                    return forward_error(view);
                }
                out.placeholders.push_back(
                    {.name = name, .prompt = view->string("prompt"), .default_value = view->string("default")});
            }
        }
        std::ranges::sort(out.placeholders, {}, &Placeholder::name);
        return out;
    });
}

Result<Template> load(const std::filesystem::path& dir) {
    const auto file = dir / kTemplateFile;
    if (!fs::exists(file)) {
        return fail("`{}` is not a cx template: it has no `{}`", dir.string(), kTemplateFile);
    }
    return fs::read_file(file).and_then(
        [&](const std::string& text) { return parse(text, dir).transform_error(in_source(file.string(), text)); });
}

Result<Source> parse_source(std::string_view text, const std::optional<std::string>& tag,
                            const std::optional<std::string>& branch, const std::optional<std::string>& rev) {
    const int refs = (tag ? 1 : 0) + (branch ? 1 : 0) + (rev ? 1 : 0);
    if (refs > 1) {
        return fail("use at most one of `--tag`, `--branch` and `--rev`");
    }
    std::string url{text};
    std::string subdir;
    const bool is_git =
        url.find("://") != std::string::npos || url.ends_with(".git") || url.find(".git?") != std::string::npos;
    if (!is_git) {
        if (refs > 0) {
            return fail("`--tag`, `--branch` and `--rev` only apply to a git template, and `{}` is a directory", text);
        }
        return Source{.dir = std::filesystem::path{url}, .git = {}, .subdir = {}};
    }
    if (const auto query = url.find('?'); query != std::string::npos) {
        const auto params = url.substr(query + 1);
        url.erase(query);
        if (!params.starts_with("dir=") || params.size() == 4) {
            return fail("unknown query `?{}` in the template URL; only `?dir=<subdirectory>` is supported", params);
        }
        subdir = params.substr(4);
        const std::filesystem::path sub{subdir};
        if (sub.is_absolute() || std::ranges::any_of(sub, [](const auto& part) { return part == ".."; })) {
            return fail("`?dir={}` must be a subdirectory of the repository", subdir);
        }
    }
    return Source{.dir = {}, .git = GitSource{.url = url, .tag = tag, .branch = branch, .rev = rev}, .subdir = subdir};
}

Result<std::filesystem::path> fetch(const Source& source) {
    if (source.git.url.empty()) {
        if (!fs::is_directory(source.dir)) {
            return fail("template directory `{}` does not exist", source.dir.string());
        }
        return fs::absolute(source.dir);
    }
    const auto name = repository_name(source.git.url);
    return git::resolve(name, source.git)
        .and_then([&](const std::string& commit) { return git::checkout(name, source.git, commit); })
        .and_then([&](const std::filesystem::path& checkout) -> Result<std::filesystem::path> {
            auto dir = source.subdir.empty() ? checkout : checkout / source.subdir;
            if (!fs::is_directory(dir)) {
                return fail("the template repository `{}` has no directory `{}`", source.git.url, source.subdir);
            }
            return dir;
        })
        .transform_error(context(std::format("failed to fetch the template `{}`", source.git.url)));
}

std::string substitute(std::string_view text, const std::map<std::string, std::string, std::less<>>& values) {
    std::string out;
    out.reserve(text.size());
    std::size_t pos = 0;
    while (pos < text.size()) {
        const auto open = text.find("{{", pos);
        if (open == std::string_view::npos) {
            break;
        }
        const auto close = text.find("}}", open + 2);
        if (close == std::string_view::npos) {
            break;
        }
        out.append(text.substr(pos, open - pos));
        const auto key = text.substr(open + 2, close - open - 2);
        if (auto it = values.find(key); it != values.end()) {
            out += it->second;
        } else {
            out.append(text.substr(open, close + 2 - open)); // not ours: another tool's syntax
        }
        pos = close + 2;
    }
    out.append(text.substr(pos));
    return out;
}

Result<std::map<std::string, std::string, std::less<>>>
values(const Template& tmpl, const std::map<std::string, std::string, std::less<>>& builtins,
       const std::map<std::string, std::string, std::less<>>& defines, const std::optional<Ask>& ask) {
    auto out = builtins;
    for (const auto& [key, _] : defines) {
        if (builtins.contains(key)) {
            return fail("`--define {}=...`: `{}` is built in (use `--name` for the package name)", key, key);
        }
        if (!std::ranges::contains(tmpl.placeholders, key, &Placeholder::name)) {
            std::string known;
            for (const auto& p : tmpl.placeholders) {
                known += (known.empty() ? "`" : ", `") + p.name + "`";
            }
            return fail("`--define {}=...`: the template has no placeholder `{}`{}", key, key,
                        known.empty() ? std::string{} : std::format(" (it has {})", known));
        }
    }
    std::vector<std::string> missing;
    for (const auto& placeholder : tmpl.placeholders) {
        if (auto it = defines.find(placeholder.name); it != defines.end()) {
            out[placeholder.name] = it->second;
            continue;
        }
        if (ask) {
            auto answer = (*ask)(placeholder);
            if (answer && !answer->empty()) {
                out[placeholder.name] = std::move(*answer);
                continue;
            }
        }
        if (placeholder.default_value) {
            out[placeholder.name] = *placeholder.default_value;
            continue;
        }
        missing.push_back(placeholder.name);
    }
    if (!missing.empty()) {
        std::string defs;
        for (const auto& name : missing) {
            defs += std::format(" --define {}=<VALUE>", name);
        }
        return fail("the template needs a value for {}; pass{}",
                    missing.size() == 1 ? "`" + missing[0] + "`" : std::format("{} placeholders", missing.size()),
                    defs);
    }
    return out;
}

Result<std::vector<File>> render(const Template& tmpl, const std::map<std::string, std::string, std::less<>>& values) {
    auto files = fs::list_files(tmpl.dir, true);
    if (!files) {
        return forward_error(files);
    }
    std::vector<File> out;
    std::set<std::string> seen;
    for (const auto& file : *files) {
        const auto relative = file.lexically_relative(tmpl.dir).generic_string();
        if (relative == kTemplateFile || relative == ".git" || relative.starts_with(".git/") ||
            std::ranges::any_of(tmpl.exclude,
                                [&](const std::string& glob) { return fs::glob_match(glob, relative); })) {
            continue;
        }
        const auto target = substitute(relative, values);
        const std::filesystem::path target_path{target};
        if (target.empty() || target_path.is_absolute() ||
            std::ranges::any_of(target_path, [](const auto& part) { return part == ".."; })) {
            return fail("the template's file `{}` becomes `{}`, which is outside the new project", relative, target);
        }
        if (!seen.insert(target).second) {
            return fail("two of the template's files become `{}`", target);
        }
        auto content = fs::read_file(file);
        if (!content) {
            return forward_error(content);
        }
        std::error_code ec;
        const auto perms = std::filesystem::status(file, ec).permissions();
        File entry{.path = target_path,
                   .content = {},
                   .binary = content->find('\0') != std::string::npos,
                   .executable = !ec && (perms & std::filesystem::perms::owner_exec) != std::filesystem::perms::none};
        entry.content = entry.binary ? std::move(*content) : substitute(*content, values);
        out.push_back(std::move(entry));
    }
    std::ranges::sort(out, {}, &File::path);
    return out;
}

namespace {

/// `embedded-cortex-m`: a freestanding Cortex-M3 program for QEMU's lm3s6965evb board, with its
/// own vector table and start-up code; `cx run` under QEMU reports `main()`'s result through
/// semihosting.
constexpr std::string_view kCortexManifest = R"([package]
name = "{{name}}"
version = "0.1.0"
authors = {{authors}}
language = "c++"
standard = 23
# Built without the hosted C++ library: other freestanding packages may depend on it.
freestanding = true

# Firmware settings, for every target without an operating system. First add the target,
# which finds arm-none-eabi-gcc and QEMU:
#   cx target add thumbv7m-none-eabi
#   cx run --target thumbv7m-none-eabi
[target.'cfg(target_os = "none")'.build]
freestanding = true
linker-script = "memory.x"
binary-formats = ["elf", "bin", "hex"]
)";

constexpr std::string_view kCortexLinkerScript =
    R"(/* The memory of the TI LM3S6965 (QEMU's lm3s6965evb board): change it for your chip. */
MEMORY
{
    FLASH (rx) : ORIGIN = 0x00000000, LENGTH = 256K
    RAM (rwx) : ORIGIN = 0x20000000, LENGTH = 64K
}

ENTRY(Reset_Handler)
/* The vector table lives in the package's library: keep it even though nothing calls it. */
EXTERN(cx_vector_table)

SECTIONS
{
    .vector_table ORIGIN(FLASH) : { KEEP(*(.vector_table)) } > FLASH
    .text : { *(.text .text.*) *(.rodata .rodata.*) . = ALIGN(4); } > FLASH
    .init_array : {
        __init_array_start = .;
        KEEP(*(SORT(.init_array.*)))
        KEEP(*(.init_array))
        __init_array_end = .;
    } > FLASH
    .ARM.exidx : { *(.ARM.exidx*) } > FLASH
    _sidata = LOADADDR(.data);
    .data : { _sdata = .; *(.data .data.*) . = ALIGN(4); _edata = .; } > RAM AT > FLASH
    .bss (NOLOAD) : { _sbss = .; *(.bss .bss.*) *(COMMON) . = ALIGN(4); _ebss = .; } > RAM
    _estack = ORIGIN(RAM) + LENGTH(RAM);
}
)";

constexpr std::string_view kCortexStartup =
    R"(// Start-up code for Cortex-M: the vector table, and the reset handler that prepares RAM,
// runs static constructors and calls main(). Built for the host (`cx run` without
// `--target`), the program starts as usual and this file is empty.
#if defined(__ARM_ARCH) && !__STDC_HOSTED__
#include <cstdint>

extern "C" {
extern std::uint32_t _sidata[];
extern std::uint32_t _sdata[];
extern std::uint32_t _edata[];
extern std::uint32_t _sbss[];
extern std::uint32_t _ebss[];
extern std::uint32_t _estack[];
extern void (*__init_array_start[])();
extern void (*__init_array_end[])();
int main();
void Reset_Handler();
}

namespace {

/// Ends the program through semihosting (QEMU, debuggers): SYS_EXIT with
/// ADP_Stopped_ApplicationExit, or ADP_Stopped_RunTimeErrorUnknown for a failure.
[[noreturn]] void exit_program(int code) {
    const std::uint32_t reason = code == 0 ? 0x20026U : 0x20023U;
    asm volatile("mov r0, #0x18\n\tmov r1, %0\n\tbkpt 0xab" : : "r"(reason) : "r0", "r1", "memory");
    while (true) {
    }
}

void default_handler() {
    while (true) {
    }
}

} // namespace

extern "C" void Reset_Handler() {
    for (std::uint32_t *src = _sidata, *dst = _sdata; dst < _edata;) {
        *dst++ = *src++;
    }
    for (std::uint32_t* word = _sbss; word < _ebss;) {
        *word++ = 0;
    }
    for (auto* constructor = __init_array_start; constructor < __init_array_end; ++constructor) {
        (*constructor)();
    }
    exit_program(main());
}

using Handler = void (*)();

// The initial stack pointer, the reset handler, then the core's exceptions.
extern "C" __attribute__((section(".vector_table"), used)) const Handler cx_vector_table[16] = {
    reinterpret_cast<Handler>(_estack), Reset_Handler,   default_handler, default_handler,
    default_handler,                    default_handler, default_handler, nullptr,
    nullptr,                            nullptr,         nullptr,         default_handler,
    default_handler,                    nullptr,         default_handler, default_handler,
};
#endif
)";

constexpr std::string_view kCortexMain = R"(namespace {

// A real program would drive the board's peripherals here; this one only computes.
volatile int counter = 0;

} // namespace

int main() {
    for (int i = 0; i < 10; ++i) {
        counter = counter + 1;
    }
    return counter == 10 ? 0 : 1;
}
)";

constexpr std::string_view kCortexTemplate = R"([template]
description = "A freestanding Cortex-M program with a linker script, start-up code and a QEMU runner"
exclude = ["cx-template.toml"]
)";

} // namespace

std::vector<std::string_view> builtin_names() { return {"embedded-cortex-m"}; }

Result<std::optional<std::filesystem::path>> builtin(std::string_view name) {
    if (name != "embedded-cortex-m") {
        return std::optional<std::filesystem::path>{};
    }
    auto cache = fs::cache_dir();
    if (!cache) {
        return forward_error(cache);
    }
    const auto dir = *cache / "templates" / std::format("{}-{}", name, kVersion);
    const std::array<std::pair<std::string_view, std::string_view>, 5> files{{{"cx-template.toml", kCortexTemplate},
                                                                              {"cx.toml", kCortexManifest},
                                                                              {"memory.x", kCortexLinkerScript},
                                                                              {"src/startup.cpp", kCortexStartup},
                                                                              {"src/main.cpp", kCortexMain}}};
    for (const auto& [file, text] : files) {
        if (auto written = fs::write_if_changed(dir / file, std::string{text}); !written) {
            return forward_error(written);
        }
    }
    return std::optional{dir};
}

} // namespace cx::templates

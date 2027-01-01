/**
 * @file inspect.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief `cx expand`, `cx asm` and `cx debug`: rewritten compile commands,
 *        assembly listings and debugger command lines.
 */
#include "cx/commands/inspect.hpp"

#include "cx/buildsys/check.hpp"
#include "cx/support/fs.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <initializer_list>
#include <map>
#include <memory>
#include <set>
#include <utility>

#if __has_include(<cxxabi.h>)
#include <cxxabi.h>
#define CX_HAS_CXXABI 1
#endif

namespace cx::inspect {

namespace {

std::string lower(std::string_view text) {
    std::string out{text};
    std::ranges::transform(out, out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

std::string_view trim(std::string_view text) {
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) {
        text.remove_prefix(1);
    }
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r')) {
        text.remove_suffix(1);
    }
    return text;
}

std::vector<std::string_view> split_lines(std::string_view text) {
    std::vector<std::string_view> out;
    while (!text.empty()) {
        const auto end = text.find('\n');
        out.push_back(text.substr(0, end));
        if (end == std::string_view::npos) {
            break;
        }
        text.remove_prefix(end + 1);
    }
    return out;
}

/// Whitespace-separated words, for directives such as `.type foo, @function`.
std::vector<std::string_view> words(std::string_view text) {
    std::vector<std::string_view> out;
    std::size_t i = 0;
    while (i < text.size()) {
        while (i < text.size() && (text[i] == ' ' || text[i] == '\t' || text[i] == ',')) {
            ++i;
        }
        const auto start = i;
        while (i < text.size() && text[i] != ' ' && text[i] != '\t' && text[i] != ',') {
            ++i;
        }
        if (i > start) {
            out.push_back(text.substr(start, i - start));
        }
    }
    return out;
}

/// The label a line defines (`foo:` at the start of the line, maybe followed by a comment).
std::optional<std::string_view> label_of(std::string_view line) {
    if (line.empty() || line.front() == ' ' || line.front() == '\t' || line.front() == '#' || line.front() == ';') {
        return std::nullopt;
    }
    std::size_t end = 0;
    if (line.front() == '"') {
        end = line.find('"', 1);
        if (end == std::string_view::npos || end + 1 >= line.size() || line[end + 1] != ':') {
            return std::nullopt;
        }
        return line.substr(1, end - 1);
    }
    while (end < line.size() && line[end] != ':' && line[end] != ' ' && line[end] != '\t') {
        ++end;
    }
    if (end == line.size() || line[end] != ':') {
        return std::nullopt;
    }
    return line.substr(0, end);
}

bool starts_with_any(std::string_view text, std::initializer_list<std::string_view> prefixes) {
    return std::ranges::any_of(prefixes, [&](std::string_view p) { return text.starts_with(p); });
}

bool is_digits(std::string_view text) {
    return !text.empty() && std::ranges::all_of(text, [](unsigned char c) { return std::isdigit(c) != 0; });
}

/// Labels the compilers write for unwinding and debug information, never jumped to.
bool is_bookkeeping_label(std::string_view label) {
    for (std::string_view prefix :
         {".LFB",    ".LFE",   ".LVL",    ".LBE",      ".LBB",  ".Ltmp",   ".Lfunc_begin", ".Lfunc_end",
          ".Ldebug", ".Ltext", ".Letext", ".Lsection", ".Lcu_", ".Linfo_", ".Lline_",      ".Lnames",
          ".Laddr",  ".Lstr",  ".LASF",   ".LLST",     ".LLRL", ".LVU",    ".LCFI"}) {
        if (label.starts_with(prefix)) {
            // GCC's `.LBB3` is a lexical block; Clang's `.LBB0_2` is a basic block, which is kept.
            const auto rest = label.substr(prefix.size());
            return prefix != ".LBB" || is_digits(rest);
        }
    }
    return false;
}

/// Directives that say nothing about the code: unwinding, line tables, the toolchain's name.
bool is_bookkeeping_directive(std::string_view trimmed) {
    return starts_with_any(trimmed, {".cfi_", ".loc", ".file", ".ident", ".addrsig", ".Lfunc_end", ".size", ".type",
                                     ".section\t.note.GNU-stack", ".section .note.GNU-stack", ".build_version",
                                     ".subsections_via_symbols", ".seh_"});
}

bool is_debug_section(std::string_view trimmed) {
    if (!trimmed.starts_with(".section")) {
        return false;
    }
    const auto rest = trim(trimmed.substr(8));
    return rest.starts_with(".debug_") || rest.starts_with("__DWARF") || rest.starts_with(".note.gnu.property");
}

/// Ends the debug-information part a `.section .debug_*` started: any other section.
bool is_section_change(std::string_view trimmed) {
    return trimmed.starts_with(".section") || trimmed == ".text" || trimmed == ".data" || trimmed == ".bss" ||
           trimmed.starts_with(".text\t") || trimmed.starts_with(".text ");
}

bool symbol_char(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_' || c == '.' || c == '$';
}

/// Replaces every mangled name in a line by its demangled form.
std::string demangle_line(std::string_view line) {
    std::string out;
    std::size_t i = 0;
    while (i < line.size()) {
        const bool at_start = i == 0 || !symbol_char(line[i - 1]);
        const bool mangled = at_start && (line.substr(i).starts_with("_Z") || line.substr(i).starts_with("__Z"));
        if (!mangled) {
            out += line[i++];
            continue;
        }
        auto end = i;
        while (end < line.size() && symbol_char(line[end])) {
            ++end;
        }
        const auto symbol = line.substr(i, end - i);
        out += demangle(symbol).value_or(std::string{symbol});
        i = end;
    }
    return out;
}

/// The listing without bookkeeping lines and debug sections.
std::vector<std::string> clean(const std::vector<std::string_view>& lines) {
    std::vector<std::string> out;
    bool in_debug = false;
    for (const auto line : lines) {
        const auto trimmed = trim(line);
        if (is_debug_section(trimmed)) {
            in_debug = true;
            continue;
        }
        if (in_debug) {
            if (!is_section_change(trimmed)) {
                continue;
            }
            in_debug = false;
        }
        if (const auto label = label_of(line); label && is_bookkeeping_label(*label)) {
            continue;
        }
        if (is_bookkeeping_directive(trimmed)) {
            continue;
        }
        out.push_back(demangle_line(line));
    }
    return out;
}

std::string join(const std::vector<std::string>& lines) {
    std::string out;
    for (const auto& line : lines) {
        out += line;
        out += '\n';
    }
    return out;
}

/// The name MSVC writes after `PROC`: `?f@@YAHH@Z PROC ; f, COMDAT` -> "f".
std::string masm_name(std::string_view line, std::string_view symbol) {
    const auto semicolon = line.find(';');
    if (semicolon == std::string_view::npos) {
        return std::string{symbol};
    }
    auto comment = trim(line.substr(semicolon + 1));
    if (const auto comdat = comment.rfind(", COMDAT"); comdat != std::string_view::npos) {
        comment = comment.substr(0, comdat);
    }
    return comment.empty() ? std::string{symbol} : std::string{comment};
}

} // namespace

std::vector<std::string> preprocess_command(const std::vector<std::string>& arguments, bool line_markers) {
    if (arguments.empty()) {
        return {};
    }
    const bool msvc = check::is_msvc(arguments.front());
    std::vector<std::string> out;
    for (auto& a : check::without_outputs(arguments)) {
        if (!msvc && a == "-c") {
            continue;
        }
        out.push_back(std::move(a));
    }
    if (msvc) {
        out.insert(out.begin() + 1, line_markers ? "/E" : "/EP");
    } else if (line_markers) {
        out.insert(out.begin() + 1, "-E");
    } else {
        out.insert(out.begin() + 1, {"-E", "-P"});
    }
    return out;
}

std::vector<std::string> assembly_command(const std::vector<std::string>& arguments,
                                          const std::filesystem::path& output, Syntax syntax, bool source) {
    if (arguments.empty()) {
        return {};
    }
    const bool msvc = check::is_msvc(arguments.front());
    std::vector<std::string> out;
    bool has_debug = false;
    for (auto& a : check::without_outputs(arguments)) {
        // Link-time optimization would write the compiler's IR instead of assembly.
        if (msvc ? (a == "/GL" || a == "-GL") : (a == "-c" || a.starts_with("-flto") || a == "-ffat-lto-objects")) {
            continue;
        }
        if (!msvc && a.starts_with("-masm=") && syntax != Syntax::Default) {
            continue;
        }
        has_debug = has_debug || (!msvc && a.starts_with("-g") && a != "-g0");
        out.push_back(std::move(a));
    }
    std::vector<std::string> added;
    if (msvc) {
        added = {source ? "/FAs" : "/FA", "/Fa" + output.string(),
                 "/Fo" + (output.parent_path() / (output.stem().string() + ".obj")).string()};
    } else {
        added = {"-S", "-o", output.string()};
        if (syntax == Syntax::Intel) {
            added.emplace_back("-masm=intel");
        } else if (syntax == Syntax::Att) {
            added.emplace_back("-masm=att");
        }
        if (source && !has_debug) {
            added.emplace_back("-g");
        }
    }
    out.insert(out.begin() + 1, added.begin(), added.end());
    return out;
}

std::optional<std::string> demangle(std::string_view symbol) {
#ifdef CX_HAS_CXXABI
    // Mach-O symbols carry an extra leading underscore.
    if (symbol.starts_with("__Z")) {
        symbol.remove_prefix(1);
    }
    if (!symbol.starts_with("_Z")) {
        return std::nullopt;
    }
    struct FreeDeleter {
        void operator()(char* p) const { std::free(p); }
    };
    const std::string name{symbol};
    int status = 0;
    const std::unique_ptr<char, FreeDeleter> out{abi::__cxa_demangle(name.c_str(), nullptr, nullptr, &status)};
    if (status != 0 || !out) {
        return std::nullopt;
    }
    return std::string{out.get()};
#else
    (void)symbol;
    return std::nullopt;
#endif
}

std::vector<Function> functions(std::string_view listing) {
    const auto lines = split_lines(listing);
    std::set<std::string, std::less<>> typed;
    bool masm = false;
    for (const auto line : lines) {
        const auto trimmed = trim(line);
        const auto w = words(trimmed);
        if (w.size() >= 3 && w[0] == ".type" && (w[2] == "@function" || w[2] == "%function" || w[2] == "STT_FUNC")) {
            typed.emplace(w[1]);
        }
        if (w.size() >= 2 && w[1] == "PROC") {
            masm = true;
        }
    }
    std::vector<Function> out;
    std::optional<Function> current;
    const auto finish = [&] {
        if (current) {
            out.push_back(std::move(*current));
            current.reset();
        }
    };
    for (const auto line : lines) {
        const auto trimmed = trim(line);
        if (masm) {
            const auto w = words(trimmed);
            if (w.size() >= 2 && w[1] == "PROC") {
                finish();
                current = Function{.symbol = std::string{w[0]}, .name = masm_name(line, w[0]), .lines = {}};
            }
            if (current) {
                current->lines.emplace_back(line);
                if (w.size() >= 2 && w[1] == "ENDP") {
                    finish();
                }
            }
            continue;
        }
        const auto label = label_of(line);
        const bool starts = label && (typed.empty() ? !starts_with_any(*label, {"L", ".", "ltmp", "lCPI", "_OUTLINED"})
                                                    : typed.contains(*label));
        if (starts) {
            finish();
            current = Function{
                .symbol = std::string{*label}, .name = demangle(*label).value_or(std::string{*label}), .lines = {}};
        }
        if (!current) {
            continue;
        }
        if (!typed.empty() && trimmed.starts_with(".size")) {
            const auto w = words(trimmed);
            if (w.size() >= 2 && w[1] == current->symbol) {
                finish();
                continue;
            }
        }
        current->lines.emplace_back(line);
        if (typed.empty() && trimmed.starts_with(".cfi_endproc")) {
            finish();
        }
    }
    finish();
    return out;
}

Result<std::string> select_assembly(std::string_view listing, const std::optional<std::string>& filter) {
    if (!filter) {
        return join(clean(split_lines(listing)));
    }
    const auto all = functions(listing);
    std::string out;
    for (const auto& f : all) {
        if (f.name.find(*filter) == std::string::npos && f.symbol.find(*filter) == std::string::npos) {
            continue;
        }
        std::vector<std::string_view> lines{f.lines.begin(), f.lines.end()};
        auto cleaned = clean(lines);
        // The label as the reader knows the function.
        if (!cleaned.empty() && f.name != f.symbol && label_of(f.lines.front())) {
            cleaned.front() = f.name + ":";
        }
        out += (out.empty() ? "" : "\n") + join(cleaned);
    }
    if (out.empty()) {
        std::vector<std::string> names;
        for (const auto& f : all) {
            names.push_back(f.name);
        }
        std::ranges::sort(names);
        names.erase(std::ranges::unique(names).begin(), names.end());
        if (names.empty()) {
            return fail("no function matches `{}`: the file defines no functions", *filter);
        }
        std::string list;
        for (std::size_t i = 0; i < names.size() && i < 20; ++i) {
            list += std::format("\n    {}", names[i]);
        }
        if (names.size() > 20) {
            list += std::format("\n    ... and {} more", names.size() - 20);
        }
        return fail("no function matches `{}`; the file defines:{}", *filter, list);
    }
    return out;
}

std::string annotate_source(std::string_view listing, const std::filesystem::path& directory) {
    std::map<std::string, std::filesystem::path, std::less<>> files;
    std::map<std::filesystem::path, std::optional<std::vector<std::string>>> contents;
    const auto unquote = [](std::string_view w) {
        return w.size() >= 2 && w.front() == '"' && w.back() == '"' ? w.substr(1, w.size() - 2) : w;
    };
    std::string out;
    std::pair<std::string, std::int64_t> last{"", -1};
    for (const auto line : split_lines(listing)) {
        out += line;
        out += '\n';
        const auto trimmed = trim(line);
        const auto w = words(trimmed);
        if (w.size() >= 3 && w[0] == ".file" && is_digits(w[1])) {
            // `.file 1 "dir" "name"` (DWARF 5) or `.file 1 "path"`, maybe followed by `md5 0x...`.
            std::filesystem::path file{std::string{unquote(w[2])}};
            if (w.size() >= 4 && w[3].starts_with('"')) {
                file = std::filesystem::path{std::string{unquote(w[2])}} / std::string{unquote(w[3])};
            }
            if (file.is_relative()) {
                file = directory / file;
            }
            files[std::string{w[1]}] = file;
            continue;
        }
        if (w.size() < 3 || w[0] != ".loc" || !is_digits(w[2])) {
            continue;
        }
        const auto it = files.find(w[1]);
        if (it == files.end()) {
            continue;
        }
        const std::int64_t number = std::strtoll(std::string{w[2]}.c_str(), nullptr, 10);
        if (number <= 0 || (last.first == w[1] && last.second == number)) {
            continue;
        }
        last = {std::string{w[1]}, number};
        auto& text = contents[it->second];
        if (!text) {
            auto read = fs::read_file(it->second);
            std::vector<std::string> split;
            if (read) {
                for (const auto l : split_lines(*read)) {
                    split.emplace_back(trim(l));
                }
            }
            text = std::move(split);
        }
        const auto index = static_cast<std::size_t>(number - 1);
        if (index < text->size()) {
            out += std::format("# {}:{}: {}\n", it->second.filename().string(), number, (*text)[index]);
        }
    }
    return out;
}

Result<DebuggerChoice> parse_debugger(std::string_view value) {
    if (value.empty()) {
        return fail("`--debugger` needs `gdb`, `lldb`, `vs` or the path of a debugger");
    }
    if (value == "gdb") {
        return DebuggerChoice{.kind = Debugger::Gdb};
    }
    if (value == "lldb") {
        return DebuggerChoice{.kind = Debugger::Lldb};
    }
    if (value == "vs" || value == "devenv") {
        return DebuggerChoice{.kind = Debugger::VisualStudio};
    }
    const auto name = lower(std::filesystem::path{std::string{value}}.filename().string());
    const auto kind = name.find("lldb") != std::string::npos     ? Debugger::Lldb
                      : name.find("devenv") != std::string::npos ? Debugger::VisualStudio
                                                                 : Debugger::Gdb;
    return DebuggerChoice{.kind = kind, .program = std::string{value}};
}

Debugger default_debugger(std::string_view compiler) {
    if (check::is_msvc(compiler)) {
        return Debugger::VisualStudio;
    }
    const auto name = lower(std::filesystem::path{std::string{compiler}}.filename().string());
#ifdef __APPLE__
    (void)name;
    return Debugger::Lldb; // `c++` and `cc` are Clang there too
#else
    return name.find("clang") != std::string::npos ? Debugger::Lldb : Debugger::Gdb;
#endif
}

std::vector<std::string> debugger_command(Debugger kind, const std::string& debugger,
                                          const std::filesystem::path& program, const std::vector<std::string>& args) {
    std::vector<std::string> out{debugger};
    switch (kind) {
    case Debugger::Gdb: out.emplace_back("--args"); break;
    case Debugger::Lldb: out.emplace_back("--"); break;
    case Debugger::VisualStudio: out.emplace_back("/debugexe"); break;
    }
    out.push_back(program.string());
    out.insert(out.end(), args.begin(), args.end());
    return out;
}

bool runner_supports_debugging(const std::vector<std::string>& runner) {
    const auto name = runner.empty() ? std::string{} : std::filesystem::path{runner.front()}.filename().string();
    return name.starts_with("qemu-") && !name.starts_with("qemu-system-");
}

} // namespace cx::inspect

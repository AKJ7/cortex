/**
 * @file inspect.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief `cx expand`, `cx asm` and `cx debug` (roadmap 66): compile commands rewritten for the
 *        preprocessor and the assembler, assembly listings filtered by function, and debugger command lines.
 *
 * The commands come from the build tree's `compile_commands.json`, as `cx check` reads it, so
 * the flags and defines are exactly the build's. Everything here is a pure function of its
 * arguments; the CLI runs the results.
 */
#pragma once

#include "cx/support/error.hpp"

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cx::inspect {

/**
 * @brief A compile command turned into one that prints the preprocessed file on stdout.
 *
 * GCC and Clang get `-E` (with `-P` unless `line_markers`), MSVC `/EP` (or `/E`).
 *
 * @param arguments The build's command for the file, compiler first
 * @param line_markers Whether to keep `# <line> "<file>"` markers
 * @return The new command
 */
std::vector<std::string> preprocess_command(const std::vector<std::string>& arguments, bool line_markers);

/** @brief The assembly syntax `cx asm` asks for on x86: the compiler's default, Intel's or AT&T's. */
enum class Syntax { Default, Intel, Att };

/**
 * @brief A compile command turned into one that writes the assembly listing to `output`.
 *
 * GCC and Clang get `-S -o <output>` (with `-masm=intel` or `-masm=att`, and `-g` for
 * `source`, whose `.loc` lines `annotate_source` reads); MSVC gets `/FA` (`/FAs` for
 * `source`) with `/Fa<output>` and `/c`, which still writes an object file, into
 * `output`'s directory.
 *
 * @param arguments The build's command for the file, compiler first
 * @param output Where the listing goes
 * @param syntax Intel or AT&T syntax on x86 (MSVC only writes Intel's)
 * @param source Whether to interleave the source lines
 * @return The new command
 */
std::vector<std::string> assembly_command(const std::vector<std::string>& arguments,
                                          const std::filesystem::path& output, Syntax syntax, bool source);

/**
 * @brief The demangled form of an Itanium C++ symbol (`_Z...`, or `__Z...` on macOS).
 *
 * Uses the C++ runtime's `__cxa_demangle` where there is one.
 *
 * @param symbol The symbol as the assembler sees it
 * @return The demangled name, or nullopt if it isn't a mangled name (or there is no demangler)
 */
std::optional<std::string> demangle(std::string_view symbol);

/** @brief One function of an assembly listing. */
struct Function {
    /** The symbol as written in the listing. */
    std::string symbol;
    /** The demangled name, or the symbol when it isn't mangled. */
    std::string name;
    /** The listing's lines from the label (or `PROC`) to the end of the function. */
    std::vector<std::string> lines;
};

/**
 * @brief Splits a GAS (GCC, Clang) or MASM (MSVC `/FA`) listing into its functions.
 *
 * ELF listings mark functions with `.type <sym>, @function` and end them with `.size`;
 * Mach-O ones have neither, so every label that isn't local (`L...`, `.L...`, `ltmp...`)
 * starts one; MASM writes `<sym> PROC` ... `<sym> ENDP`.
 *
 * @param listing The assembly text
 * @return The functions in listing order
 */
std::vector<Function> functions(std::string_view listing);

/**
 * @brief The assembly `cx asm` prints: the listing without assembler bookkeeping, or only
 *        the functions whose demangled name (or symbol) contains `filter`.
 *
 * Bookkeeping is `.cfi_*`, `.loc`, `.file` and similar directives that say nothing about
 * the code.
 *
 * @param listing The assembly text (after `annotate_source`, if wanted)
 * @param filter Part of a function's name, or nullopt for the whole file
 * @return The text to print, or an error naming the functions there are when none matches
 */
Result<std::string> select_assembly(std::string_view listing, const std::optional<std::string>& filter);

/**
 * @brief Interleaves source lines into a GAS listing compiled with `-g`, as `# <file>:<line>: <text>` comments.
 *
 * Each `.loc <file> <line>` directive gets the line it names; files come from the
 * `.file <n> "<dir>" "<name>"` or `.file <n> "<path>"` directives and are read once.
 *
 * @param listing The assembly text
 * @param directory The directory relative file names are read from (the compile command's)
 * @return The annotated listing (unchanged where a file can't be read)
 */
std::string annotate_source(std::string_view listing, const std::filesystem::path& directory);

/** @brief The debugger `cx debug` starts. */
enum class Debugger { Gdb, Lldb, VisualStudio };

/** @brief A debugger chosen with `--debugger`, or by the compiler. */
struct DebuggerChoice {
    Debugger kind = Debugger::Gdb;
    /** A program given as `--debugger <PATH>`; nullopt: the tool `provision` finds. */
    std::optional<std::string> program = std::nullopt;
};

/**
 * @brief Reads `--debugger`: `gdb`, `lldb`, `vs`, or a program, whose name tells its kind.
 *
 * A program whose file name contains `lldb` is driven like LLDB, `devenv` like Visual
 * Studio, anything else like GDB.
 *
 * @param value The option's value
 * @return The choice, or an error for an empty value
 */
Result<DebuggerChoice> parse_debugger(std::string_view value);

/**
 * @brief The debugger that fits a compiler: LLDB for Clang (and on macOS), Visual Studio's for MSVC, else GDB.
 *
 * @param compiler The compiler of a compile command (a path or a name)
 * @return The debugger's kind
 */
Debugger default_debugger(std::string_view compiler);

/**
 * @brief The command line that starts `program` with `args` under a debugger.
 *
 * GDB: `gdb --args <program> <args>`; LLDB: `lldb -- <program> <args>`; Visual Studio:
 * `devenv /debugexe <program> <args>`.
 *
 * @param kind The debugger's kind
 * @param debugger The debugger program
 * @param program The program to debug
 * @param args Its arguments
 * @return The command
 */
std::vector<std::string> debugger_command(Debugger kind, const std::string& debugger,
                                          const std::filesystem::path& program, const std::vector<std::string>& args);

/**
 * @brief Whether a runner (`[target.<triple>] runner`) can wait for a debugger: QEMU's user mode, with `-g <port>`.
 *
 * @param runner The runner's command
 * @return Whether `cx debug --target` can use it
 */
bool runner_supports_debugging(const std::vector<std::string>& runner);

} // namespace cx::inspect

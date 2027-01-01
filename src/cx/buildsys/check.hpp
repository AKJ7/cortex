#pragma once

// `cx check`: compiles a package's sources with -fsyntax-only (MSVC:
// /Zs) to find errors without generating code or linking. The commands come from
// the build tree's compile_commands.json, so the flags are exactly a build's.
//
// A file is checked again only when its command or one of the files its depfile
// lists changed. The output of a check is kept with its stamp, so warnings are
// shown again on later runs.

#include "cx/support/error.hpp"

#include <cstddef>
#include <filesystem>
#include <functional>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace cx::check {

struct CompileCommand {
    std::filesystem::path directory;
    std::filesystem::path file;
    std::vector<std::string> arguments;
};

/// Reads compile_commands.json (an array of objects with `directory`, `file` and
/// `command` or `arguments`).
Result<std::vector<CompileCommand>> parse_compile_commands(std::string_view json);

/// Splits a command line as a POSIX shell would, or with Windows rules.
std::vector<std::string> split_command(std::string_view command, bool windows);

/// Whether a compiler takes MSVC-style options (cl, clang-cl).
bool is_msvc(std::string_view compiler);

/**
 * @brief A compile command without its outputs: the object file, the depfile and a precompiled header's use.
 *
 * Shared by `cx check` and `cx expand`/`cx asm`, which add their own outputs.
 *
 * @param arguments The command, compiler first
 * @return The command without those arguments
 */
std::vector<std::string> without_outputs(const std::vector<std::string>& arguments);

/**
 * @brief Whether a compiler is NVIDIA's CUDA compiler driver, `nvcc`.
 *
 * @param compiler The compiler's path or name
 * @return Whether it is nvcc
 */
bool is_nvcc(std::string_view compiler);

/**
 * @brief A compile command turned into a check: no object file kept, and (except for MSVC)
 *        dependencies written to `depfile`.
 *
 * GCC, Clang (also compiling CUDA and HIP) and MSVC check the syntax only. nvcc has no such
 * mode, so it compiles to a throwaway object next to `depfile` (`<depfile>.o`).
 *
 * @param arguments The compile command, compiler first
 * @param depfile Where the dependencies go
 * @return The check's command
 */
std::vector<std::string> syntax_only(std::vector<std::string> arguments, const std::filesystem::path& depfile);

/**
 * @brief The CMake targets that write the module maps some sources' compile commands read.
 *
 * With CMake's Ninja generator, a source that may import modules compiles with `<object>.modmap`, which the
 * target's scan (`CMakeFiles/<target>.dir/CXX.dd`) writes. A syntax check needs those files, but not the
 * objects.
 *
 * @param commands The build tree's compile commands
 * @param files The sources that will be checked (absolute, normalized)
 * @return The Ninja targets, sorted
 */
std::vector<std::string> module_map_targets(const std::vector<CompileCommand>& commands,
                                            const std::set<std::filesystem::path>& files);

/// The prerequisites a Make-style depfile lists.
std::vector<std::string> parse_depfile(std::string_view text);

struct Options {
    std::filesystem::path build_dir;     // has compile_commands.json
    std::filesystem::path stamp_dir;     // target/<profile>/check/
    std::set<std::filesystem::path> files; // the sources to check (absolute)
    unsigned jobs = 1;
    /// Gets each file's compiler output (fresh or replayed), one file at a time.
    std::function<void(std::string_view)> on_output;
};

struct Summary {
    std::size_t checked = 0;
    std::size_t fresh = 0; // up to date, not run again
    std::size_t failed = 0;
};

Result<Summary> run(const Options& options);

} // namespace cx::check

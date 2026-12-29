/**
 * @file semver_check.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief `cx semver-check`: public API changes against the last published version.
 *
 * Both versions' public headers (`include/`) are compiled by Clang into a JSON AST
 * (`-Xclang -ast-dump=json`). The dump is read as a stream: only the top-level
 * declarations whose location is in the package's `include/` are parsed, the rest
 * (the standard library's, mostly) is skipped. From those cx builds a model of the API:
 * functions by signature, types, variables, enumerators and the layout of classes. The
 * comparison classifies each difference as an addition, an API break (callers stop
 * compiling) or an ABI break (the layout changes, which matters for shared libraries),
 * and the version bump says what's allowed. Class templates and their partial
 * specializations count with their members, but without a layout, which isn't fixed.
 * Template parameters are compared by position, not by name. Function bodies, `requires`
 * clauses and anything in a `detail` or anonymous namespace are ignored.
 */
#pragma once

#include "cx/project/manifest.hpp"
#include "cx/resolve/semver.hpp"
#include "cx/support/error.hpp"

#include <cstddef>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cx::semver_check {

/** @brief A function or method, by its signature. */
struct Function {
    /** "ns::parse(std::string_view, int)", as written in the headers. */
    std::string display = {};
    /** "ns::parse": what overloads share. */
    std::string name = {};
    /**
     * The function's type with typedefs resolved: return type, parameters, qualifiers. Keyed by
     * the text compared (template parameters by position), with the text to show. More than one
     * for the overloads of a class template that only differ in their `requires` clauses.
     */
    std::map<std::string, std::string> types = {};
    /** How many parameters have default arguments. */
    std::size_t defaults = 0;
    std::string file = {};
};

/** @brief A type, variable or enumerator. */
struct Entity {
    /** "struct", "class", "enum", "alias", "class template", "variable", "enumerator", ... */
    std::string kind = {};
    /** What it stands for: an alias's type, a variable's type, an enumerator's value. */
    std::string detail = {};
    std::string file = {};
    /** The key and the detail as written, when they name template parameters. */
    std::optional<std::string> shown_name = std::nullopt;
    std::optional<std::string> shown_detail = std::nullopt;
};

/** @brief A data member of a class. */
struct Field {
    std::string name = {};
    std::string type = {};
    bool is_public = true;
};

/** @brief The layout of a class that is defined in the headers. */
struct Record {
    std::string kind; // "struct", "class" or "union"
    std::string file = {};
    std::vector<Field> fields = {};
    std::vector<std::string> bases = {};
    /** Virtual functions in declaration order (their vtable slots). */
    std::vector<std::string> virtuals = {};
};

/** @brief The public API of one version. Keys are qualified names (functions: signatures). */
struct Api {
    std::map<std::string, Function> functions = {};
    std::map<std::string, Entity> types = {};
    std::map<std::string, Entity> variables = {};
    std::map<std::string, Entity> enumerators = {};
    std::map<std::string, Record> records = {};
};

/** @brief Reads a JSON AST dump as it arrives, keeping only the declarations under `include_dir`. */
class AstReader {
public:
    /** @brief What a dump is of. */
    enum class Source {
        /** The public headers: every declaration under the directory is the API. */
        Headers,
        /** A module interface unit: what it exports is the API. */
        ModuleUnit,
    };

    /**
     * @brief Starts reading.
     *
     * @param dir The package's `include/`, or its root for a module unit (absolute); only files under it matter
     * @param source What the dump is of
     */
    explicit AstReader(std::filesystem::path dir, Source source = Source::Headers);
    ~AstReader();
    AstReader(const AstReader&) = delete;
    AstReader& operator=(const AstReader&) = delete;
    AstReader(AstReader&&) noexcept;
    AstReader& operator=(AstReader&&) noexcept;

    /**
     * @brief Reads the next part of the dump.
     *
     * @param chunk Text of the dump, in order
     */
    void feed(std::string_view chunk);

    /**
     * @brief Ends the dump.
     *
     * @return The API, or an error if a declaration could not be parsed
     */
    Result<Api> finish();

private:
    struct State;
    std::unique_ptr<State> state_;
};

/**
 * @brief Reads a whole JSON AST dump (for tests).
 *
 * @param dump The text of `clang -Xclang -ast-dump=json`
 * @param dir Files under it are the API
 * @param source What the dump is of
 * @return The API, or an error
 */
Result<Api> read_api(std::string_view dump, const std::filesystem::path& dir,
                     AstReader::Source source = AstReader::Source::Headers);

/**
 * @brief Drops the source location from the types Clang names by it.
 *
 * `(lambda at /p/include/a.hpp:12:3)` becomes `(lambda)`; the same for `(unnamed struct at ...)` and
 * `(anonymous enum at ...)`. The path differs between two versions' directories, and callers can't
 * name such a type.
 *
 * @param type A type as Clang spells it
 * @return The type without locations
 */
std::string without_locations(std::string_view type);

/** @brief How much a change matters. */
enum class Level {
    /** New API: needs a minor release. */
    Addition,
    /** Callers stop compiling or change meaning: needs a major release. */
    Api,
    /** Only the binary layout changes: breaking for shared libraries. */
    Abi,
};

/** @brief One difference between two versions. */
struct Change {
    Level level = Level::Addition;
    /** "removed", "changed" or "added". */
    std::string what;
    std::string text;
    /** The header, relative to the package root. */
    std::string file;
};

/**
 * @brief Compares two versions' APIs.
 *
 * @param before The baseline
 * @param after The new version
 * @return The changes: breaking ones first, then by file and text
 */
std::vector<Change> compare(const Api& before, const Api& after);

/** @brief The result of checking a version bump. */
struct Verdict {
    /** Whether the bump allows every change. */
    bool ok = true;
    /** What the changes need: "a major", "a minor" or "no" release. */
    std::string needed;
    /** For a refused bump: "`mylib` 1.4.1 has breaking changes for a patch release". */
    std::string headline;
    /** For a refused bump: "help: publish it as 2.0.0, or restore the declarations". */
    std::string help;
    /** The message for a refused bump: the headline, the changes that refuse it and the help line. */
    std::string message;
};

/**
 * @brief Decides whether going from `from` to `to` allows the changes.
 *
 * A major bump (or a `0.x` minor bump, or any `0.0.x` bump) allows anything, a minor
 * bump (or a `0.x` patch bump) additions, a patch bump nothing visible. Pre-releases
 * allow anything.
 *
 * @param package The package's name, for the message
 * @param from The baseline version
 * @param to The new version
 * @param changes The changes
 * @param abi_matters Whether ABI breaks count (shared libraries)
 * @return The verdict
 */
Verdict judge(std::string_view package, const Version& from, const Version& to, const std::vector<Change>& changes,
              bool abi_matters);

/**
 * @brief One line per change: "  removed:  `ns::f(int)` (include/ns/f.hpp)".
 *
 * @param changes The changes
 * @param abi_matters Whether ABI breaks count; if not, they are marked as not checked
 * @return The lines
 */
std::vector<std::string> describe(const std::vector<Change>& changes, bool abi_matters);

/** @brief A dependency's module unit, compiled when the package's own modules import it. */
struct ModuleSource {
    std::filesystem::path file = {};
    /** Where it finds its package's private headers (`src/`). */
    std::filesystem::path include_dir = {};
};

/** @brief What the public headers and module interfaces need to compile on their own. */
struct HeaderSetup {
    /** The Clang that compiles them (`clang++`, or `clang` for C). */
    std::filesystem::path clang = {};
    /** Include directories of the dependencies (`-isystem`). */
    std::vector<std::filesystem::path> include_dirs = {};
    /** Extra `-D` definitions: the dependencies' feature macros. */
    std::vector<std::string> defines = {};
    /** Packages whose `<name>/export.h(pp)` the headers may include, besides the package's own. */
    std::vector<std::string> export_headers = {};
    /** `[package.metadata.cx] semver-check-exclude`: globs of headers to leave out, from the package's root. */
    std::vector<std::string> exclude = {};
    /** The dependencies' module units. */
    std::vector<ModuleSource> module_sources = {};
    /** The BMIs of `std` and `std.compat` for this package's standard, when something may import them. */
    std::vector<std::pair<std::string, std::filesystem::path>> std_modules = {};
};

/**
 * @brief Finds a Clang for the API dump: the given compiler if it is Clang, else `clang++`/`clang` in PATH.
 *
 * @param language The package's language
 * @param compiler The project's C++ (or C) compiler, if known
 * @return The program, or an error that says how to get Clang
 */
Result<std::filesystem::path> find_clang(Language language, const std::optional<std::filesystem::path>& compiler);

/**
 * @brief The `semver-check-exclude` patterns of a package that no header matches: typos, or files that moved.
 *
 * @param package The package (its root holds `include/`)
 * @return The patterns, as written
 */
std::vector<std::string> unmatched_excludes(const Manifest& package);

/**
 * @brief Compiles a package's public headers and module interfaces with Clang and reads their API.
 *
 * Writes a translation unit that includes every header in `include/` that isn't excluded, and stand-ins
 * for the generated export headers, into `work_dir`. Module interface units are compiled there in the
 * order their imports need; of them, the exported declarations are the API.
 *
 * @param package The package (its root holds `include/`)
 * @param features Its enabled features, as `CX_FEATURE_*` macros
 * @param setup Clang and what the headers need
 * @param work_dir Where the translation unit and export headers go
 * @return The API, or an error with Clang's first lines when the headers or modules don't compile
 */
Result<Api> extract(const Manifest& package, const std::vector<std::string>& features, const HeaderSetup& setup,
                    const std::filesystem::path& work_dir);

/**
 * @brief The `abidiff` result as a level.
 *
 * libabigail's exit status has bit flags: 1 an error, 2 a usage error, 4 an ABI
 * change, 8 an incompatible one. It only sets 8 for removed symbols, so for 4 the
 * report's summary decides: removed or changed functions or variables (a changed
 * layout of a type they use, say) break the ABI, added ones don't.
 *
 * @param status The exit status
 * @param report What abidiff printed
 * @return nullopt for no change, `Addition` for compatible changes, `Abi` for breaking
 *         ones, or an error for flags 1 and 2
 */
Result<std::optional<Level>> abidiff_level(int status, std::string_view report);

/**
 * @brief The summary lines of an `abidiff` report, on one line.
 *
 * @param report What abidiff printed
 * @return "Functions changes summary: 0 Removed, 1 Changed, 0 Added function; ..."
 */
std::string abidiff_summary(std::string_view report);

} // namespace cx::semver_check

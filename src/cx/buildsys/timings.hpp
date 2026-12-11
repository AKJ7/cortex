/**
 * @file timings.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief `cx build --timings` (roadmap 51): cx's phases, Ninja's log, Clang's time traces, and the report.
 *
 * Ninja logs every edge it runs in `<build>/.ninja_log` (start and end in milliseconds
 * since that Ninja started, plus the output path). The log keeps earlier runs' entries,
 * so the lines that were there before a build are set aside, and only the new ones count.
 * Outputs are attributed to packages through the target names the generated CMake uses
 * (`CMakeFiles/cx_<id>....dir/`, `_deps/<name>/`). With `--timings=trace`, the root's
 * sources are compiled with `-ftime-trace` (Clang), and the `.json` file next to each
 * object is summed by header and template.
 */
#pragma once

#include "cx/support/error.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cx::timings {

/** @brief What `--timings[=<KIND>]` asks for. */
struct Options {
    /** `json`: also a `timing-info` message per package with `--message-format json`. */
    bool json = false;
    /** `trace`: compile the root package with `-ftime-trace` and summarize the traces. */
    bool trace = false;
};

/**
 * @brief Parses the value of `--timings`.
 *
 * @param text Empty or `html` (the report only), `json` or `trace`
 * @return The options, or an error naming the accepted values
 */
Result<Options> parse_options(std::string_view text);

/** @brief One of cx's own steps: resolving, configuring, compiling... */
struct Phase {
    std::string name;
    /** Seconds since the build started. */
    double start = 0;
    double duration = 0;
};

/** @brief One line of `.ninja_log`. */
struct NinjaEntry {
    std::int64_t start_ms = 0;
    std::int64_t end_ms = 0;
    std::string output;
};

/**
 * @brief The entries of a `.ninja_log` that are not in an earlier copy of it.
 *
 * Ninja appends to its log, and sometimes rewrites it with only the newest entry per
 * output; either way an entry of this run is a line the earlier copy doesn't have.
 *
 * @param before The log's text before the build (empty if there was none)
 * @param after The log's text after it
 * @return The new entries, in the log's order; lines that don't parse are skipped
 */
std::vector<NinjaEntry> new_entries(std::string_view before, std::string_view after);

/** @brief Which package an output belongs to, from the generated CMake's names. */
struct Attribution {
    /** CMake target names or their prefixes (`cx_fmt`, `cx_test`) and their packages; the longest match wins. */
    std::vector<std::pair<std::string, std::string>> targets;
    /** File names of linked outputs without `lib` and extensions (`fmt`, `hello`), and their packages. */
    std::map<std::string, std::string> files;
};

/**
 * @brief The package an output of the build belongs to.
 *
 * @param output A path from `.ninja_log`
 * @param attribution The names the generated CMake used
 * @return The package's name, or "other" (CMake's own steps, unknown targets)
 */
std::string attribute(std::string_view output, const Attribution& attribution);

/** @brief One thing Ninja ran: a compile, a link, a custom command. */
struct Unit {
    std::string package;
    std::string output;
    /** Seconds since the build started. */
    double start = 0;
    double duration = 0;
    /** An object file (or module interface), not a link or a custom step. */
    bool compile = true;
};

/** @brief Seconds spent in one header or template, summed over the traces. */
struct TraceItem {
    std::string name;
    double seconds = 0;
    std::size_t count = 0;
};

/** @brief What `-ftime-trace` files say, summed. */
struct Trace {
    std::size_t files = 0;
    /** Headers (`Source` events), inclusive of what they include, slowest first. */
    std::vector<TraceItem> headers;
    /** Template instantiations, slowest first. */
    std::vector<TraceItem> instantiations;
};

/**
 * @brief Adds one `-ftime-trace` file to running totals.
 *
 * @param text The file's JSON (`{"traceEvents": [...]}`)
 * @param headers Seconds and count per header, added to
 * @param instantiations Seconds and count per instantiated template, added to
 * @return Nothing, or an error if the file isn't a trace
 */
Result<void> add_trace(std::string_view text, std::map<std::string, TraceItem>& headers,
                       std::map<std::string, TraceItem>& instantiations);

/**
 * @brief Totals sorted slowest first (then by name), at most `limit` of them.
 *
 * @param totals What add_trace() summed
 * @param limit The most items to keep
 * @return The items
 */
std::vector<TraceItem> slowest(const std::map<std::string, TraceItem>& totals, std::size_t limit);

/** @brief One package's share of the build. */
struct PackageTimes {
    std::string package;
    std::size_t units = 0;
    /** The sum of its units' durations. */
    double duration = 0;
    /** When its first unit started and its last one ended (seconds since the build started). */
    double start = 0;
    double end = 0;
};

/** @brief Everything the report shows. */
struct Report {
    std::string profile;
    unsigned jobs = 1;
    /** The whole build, in seconds. */
    double total = 0;
    std::vector<Phase> phases;
    std::vector<Unit> units;
    /** Whether the build tree is Ninja's: without its log there are only phases. */
    bool ninja = true;
    std::optional<Trace> trace;
};

/**
 * @brief The packages' shares of a report, the longest first (then by name).
 *
 * @param report The report
 * @return One entry per package with units
 */
std::vector<PackageTimes> packages(const Report& report);

/**
 * @brief The report as a self-contained HTML page (inline SVG, no scripts).
 *
 * Apart from the times themselves, the page depends only on what was built.
 *
 * @param report The report
 * @param title The project's name, for the heading
 * @return The page
 */
std::string html(const Report& report, std::string_view title);

/**
 * @brief Collects a build's phases and Ninja entries while it runs.
 *
 * build() makes one when `--timings` is given; without it, nothing is measured.
 */
class Collector {
  public:
    using Clock = std::chrono::steady_clock;

    explicit Collector(Clock::time_point start) : start_(start) {}

    /**
     * @brief Records one of cx's phases.
     *
     * @param name The phase, e.g. "configure"
     * @param from When it started
     * @param to When it ended
     */
    void phase(std::string name, Clock::time_point from, Clock::time_point to);

    /**
     * @brief Remembers the build tree's `.ninja_log` before a `cmake --build`.
     *
     * @param build_dir The CMake build tree
     */
    void before_build(const std::filesystem::path& build_dir);

    /**
     * @brief Takes the entries one `cmake --build` added to `.ninja_log`.
     *
     * Their times are relative to that Ninja's start, which is taken to be when
     * before_build() was called.
     *
     * @param build_dir The CMake build tree
     */
    void after_build(const std::filesystem::path& build_dir);

    /** @brief The entries so far, with their times in seconds since the build started. */
    [[nodiscard]] const std::vector<std::pair<NinjaEntry, double>>& entries() const { return entries_; }

    /** @brief Whether a build tree had Ninja's files. */
    [[nodiscard]] bool saw_ninja() const { return ninja_; }

    /** @brief The phases so far. */
    [[nodiscard]] const std::vector<Phase>& phases() const { return phases_; }

    /** @brief Seconds since the build started. */
    [[nodiscard]] double now() const;

  private:
    Clock::time_point start_;
    std::vector<Phase> phases_;
    std::string log_before_;
    double build_offset_ = 0;
    bool ninja_ = false;
    std::vector<std::pair<NinjaEntry, double>> entries_;
};

/**
 * @brief Turns collected entries into units of a report.
 *
 * @param collector What the build collected
 * @param attribution The names the generated CMake used
 * @return The units, sorted by start, then output
 */
std::vector<Unit> units(const Collector& collector, const Attribution& attribution);

/**
 * @brief The `-ftime-trace` file Clang writes next to an object file.
 *
 * @param object The object file, e.g. `.../main.cpp.o`
 * @return `.../main.cpp.json`
 */
std::filesystem::path trace_file(const std::filesystem::path& object);

/**
 * @brief Writes the report to `target/cx-timings/cx-timing-<stamp>.html` and `cx-timing.html`.
 *
 * @param report The report
 * @param title The project's name
 * @param target_dir The project's `target/`
 * @return The path of `cx-timing.html`, or an error if a file can't be written
 */
Result<std::filesystem::path> write_report(const Report& report, std::string_view title,
                                           const std::filesystem::path& target_dir);

} // namespace cx::timings

/**
 * @file bench.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Benchmark baselines for `cx bench` (roadmap 57): reading results, saving and comparing them.
 *
 * cx asks each benchmark framework for its own machine-readable output (Google
 * Benchmark's JSON, Catch2's XML reporter, nanobench's JSON template), turns it into
 * a list of measurements, stores that as a baseline in `target/bench/<baseline>/`,
 * and compares a run against a stored baseline by benchmark name. A change within
 * the spread the framework reports counts as noise and never fails `--threshold`.
 */
#pragma once

#include "cx/formats/json.hpp"
#include "cx/support/error.hpp"

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cx::bench {

/** @brief The benchmark framework a bench program uses: where its results come from. */
enum class Harness { None, GoogleBenchmark, Nanobench, Catch2 };

/** The environment variable that names the file a bench writes its results to. */
inline constexpr std::string_view kOutputVariable = "CX_BENCH_OUTPUT";

/**
 * @brief Reads a `[[bench]] harness` value.
 *
 * @param text "google-benchmark", "nanobench", "catch2" or "none"
 * @return The harness, or an error that lists the valid values
 */
Result<Harness> parse_harness(std::string_view text);

/**
 * @brief The `harness` value of a harness, as written in cx.toml.
 *
 * @param harness The harness
 * @return "google-benchmark", "nanobench", "catch2" or "none"
 */
std::string_view to_string(Harness harness);

/**
 * @brief Guesses the harness from a package's dependency names.
 *
 * `benchmark` (or `google-benchmark`, `googlebenchmark`) wins over `nanobench`,
 * which wins over `catch2`, since Catch2 is often there for the tests only.
 *
 * @param dependencies The names of the package's dependencies and dev-dependencies
 * @return The harness, or nullopt if none of them is a known framework
 */
std::optional<Harness> detect(const std::vector<std::string>& dependencies);

/**
 * @brief The arguments that make a bench program write its results to `file`.
 *
 * nanobench has no such option: the program writes `templates::json()` to the file
 * named by `CX_BENCH_OUTPUT`, which cx always sets.
 *
 * @param harness The bench's harness
 * @param file Where the results should go
 * @return The arguments, placed before the user's own
 */
std::vector<std::string> output_arguments(Harness harness, const std::filesystem::path& file);

/** @brief One benchmark's result: its time per operation and the run-to-run spread, in nanoseconds. */
struct Measurement {
    std::string name;
    double nanoseconds = 0;
    /** The standard deviation (or median absolute error) the framework reported; nullopt: a single run. */
    std::optional<double> spread = std::nullopt;

    bool operator==(const Measurement&) const = default;
};

/**
 * @brief Reads a framework's results.
 *
 * Google Benchmark: the mean and standard deviation aggregates when the benchmark
 * ran with repetitions, else each run's `real_time`. Catch2: each
 * `<BenchmarkResults>`'s `mean` and `standardDeviation`. nanobench:
 * `median(elapsed)` per batch item, with `medianAbsolutePercentError(elapsed)` as the spread.
 *
 * @param harness The framework that wrote `text`
 * @param text The file's contents
 * @return The measurements in the file's order, or an error if it isn't that framework's format
 */
Result<std::vector<Measurement>> parse_results(Harness harness, std::string_view text);

/**
 * @brief The text of a stored baseline (cx's own JSON, independent of the framework).
 *
 * @param measurements The results to store
 * @return The file's contents, ending with a newline
 */
std::string write_baseline(const std::vector<Measurement>& measurements);

/**
 * @brief Reads a stored baseline.
 *
 * @param text The contents of a file written by `write_baseline`
 * @return The measurements, or an error if the file isn't a baseline
 */
Result<std::vector<Measurement>> read_baseline(std::string_view text);

/**
 * @brief Checks a `--save-baseline`/`--baseline` name.
 *
 * @param name The name given
 * @return Nothing, or an error if it isn't letters, digits, `-`, `_` and `.` (and not only dots)
 */
Result<void> check_baseline_name(std::string_view name);

/** @brief How a benchmark compares with the baseline. */
enum class Verdict { Faster, Slower, Noise, Unchanged, New, Missing };

/**
 * @brief The word for a verdict, in the table and the JSON `verdict`.
 *
 * @param verdict The verdict
 * @return "faster", "slower", "within-noise", "unchanged", "new" or "missing"
 */
std::string_view to_string(Verdict verdict);

/** @brief One line of a comparison. */
struct Row {
    std::string name;
    std::optional<Measurement> before = std::nullopt;
    std::optional<Measurement> after = std::nullopt;
    /** (after - before) / before; nullopt unless both sides are there. */
    std::optional<double> change = std::nullopt;
    Verdict verdict = Verdict::New;
};

/**
 * @brief Compares a run with a baseline by benchmark name.
 *
 * A difference no larger than the two spreads together is noise. Without any
 * spread, every difference counts.
 *
 * @param baseline The stored results
 * @param now This run's results
 * @return One row per benchmark of `now` (in its order), then the baseline's benchmarks missing from it
 */
std::vector<Row> compare(const std::vector<Measurement>& baseline, const std::vector<Measurement>& now);

/**
 * @brief Reads a `--threshold` value.
 *
 * @param text A percentage, such as "3%" or "2.5" (the `%` is optional)
 * @return The fraction (0.03), or an error if it isn't a positive number
 */
Result<double> parse_threshold(std::string_view text);

/**
 * @brief Whether a row fails a threshold: slower by more than it, and not noise.
 *
 * @param row A comparison row
 * @param threshold The allowed slowdown, as a fraction
 * @return true if the row is a regression beyond the threshold
 */
bool exceeds(const Row& row, double threshold);

/**
 * @brief A time with three significant digits and a unit: "1.21 µs", "84.0 ms", "512 ns".
 *
 * @param nanoseconds The time
 * @return The text
 */
std::string format_time(double nanoseconds);

/**
 * @brief A change as a signed percentage: "+15.8%", "-2.5%".
 *
 * @param change The change as a fraction
 * @return The text
 */
std::string format_change(double change);

/**
 * @brief The comparison table `cx bench --baseline` prints.
 *
 * @param baseline The baseline's name, the second column's heading
 * @param rows The rows of one or more benches
 * @return The table, one line per row after the heading, ending with a newline
 */
std::string table(std::string_view baseline, const std::vector<Row>& rows);

/**
 * @brief The `bench-result` message of one benchmark.
 *
 * @param bench The bench program
 * @param row The benchmark's row (without a baseline: `after` only, verdict New)
 * @param baseline The baseline compared with, if any
 * @return {"reason":"bench-result","bench":...,"name":...,"nanoseconds":...,...}
 */
json::Value message(std::string_view bench, const Row& row, const std::optional<std::string>& baseline);

} // namespace cx::bench

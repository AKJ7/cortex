/**
 * @file test_bench.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Tests for `cx bench`'s baselines (roadmap 57): reading results, comparing, thresholds.
 */
#include "test.hpp"

#include "cx/commands/bench.hpp"

#include <optional>
#include <string>
#include <vector>

using namespace cx;
using bench::Harness;
using bench::Measurement;
using bench::Verdict;

TEST_CASE("bench: harness names and detection") {
    const auto google = bench::parse_harness("google-benchmark");
    REQUIRE_OK(google);
    CHECK(*google == Harness::GoogleBenchmark);
    const auto catch2 = bench::parse_harness("catch2");
    REQUIRE_OK(catch2);
    CHECK(*catch2 == Harness::Catch2);
    CHECK_ERR(bench::parse_harness("gbench"));
    CHECK_EQ(bench::to_string(Harness::Nanobench), "nanobench");
    CHECK(bench::detect({"fmt", "benchmark"}) == std::optional{Harness::GoogleBenchmark});
    // Catch2 is often there for the tests: a real benchmark library wins.
    CHECK(bench::detect({"Catch2", "nanobench"}) == std::optional{Harness::Nanobench});
    CHECK(bench::detect({"catch2"}) == std::optional{Harness::Catch2});
    CHECK(!bench::detect({"fmt"}).has_value());
}

TEST_CASE("bench: output arguments per framework") {
    CHECK_EQ(bench::output_arguments(Harness::GoogleBenchmark, "/t/out.json"),
             (std::vector<std::string>{"--benchmark_out=/t/out.json", "--benchmark_out_format=json"}));
    CHECK_EQ(bench::output_arguments(Harness::Catch2, "/t/out.json"),
             (std::vector<std::string>{"--reporter", "console", "--reporter", "xml::out=/t/out.json"}));
    CHECK(bench::output_arguments(Harness::Nanobench, "/t/out.json").empty());
}

TEST_CASE("bench: Google Benchmark results, with and without repetitions") {
    const auto single = bench::parse_results(Harness::GoogleBenchmark, R"json({
      "context": {"date": "x"},
      "benchmarks": [
        {"name": "BM_parse/8", "run_name": "BM_parse/8", "run_type": "iteration", "real_time": 1.5,
         "cpu_time": 1.4, "time_unit": "us"},
        {"name": "BM_fail", "run_name": "BM_fail", "run_type": "iteration", "error_occurred": true,
         "error_message": "x", "real_time": 0, "time_unit": "ns"},
        {"name": "BM_slow", "run_name": "BM_slow", "run_type": "iteration", "real_time": 2, "time_unit": "ms"}
      ]})json");
    REQUIRE_OK(single);
    CHECK_EQ(*single, (std::vector<Measurement>{{"BM_parse/8", 1500.0, std::nullopt}, {"BM_slow", 2e6, std::nullopt}}));
    const auto repeated = bench::parse_results(Harness::GoogleBenchmark, R"json({"benchmarks": [
        {"name": "BM_x", "run_name": "BM_x", "run_type": "iteration", "real_time": 10, "time_unit": "ns"},
        {"name": "BM_x", "run_name": "BM_x", "run_type": "iteration", "real_time": 12, "time_unit": "ns"},
        {"name": "BM_x_mean", "run_name": "BM_x", "run_type": "aggregate", "aggregate_name": "mean",
         "real_time": 11, "time_unit": "ns"},
        {"name": "BM_x_median", "run_name": "BM_x", "run_type": "aggregate", "aggregate_name": "median",
         "real_time": 11, "time_unit": "ns"},
        {"name": "BM_x_stddev", "run_name": "BM_x", "run_type": "aggregate", "aggregate_name": "stddev",
         "real_time": 1, "time_unit": "ns"}]})json");
    REQUIRE_OK(repeated);
    CHECK_EQ(*repeated, (std::vector<Measurement>{{"BM_x", 11.0, 1.0}}));
    CHECK_ERR(bench::parse_results(Harness::GoogleBenchmark, R"json({"results": []})json"));
    CHECK_ERR(bench::parse_results(Harness::GoogleBenchmark, "not json"));
}

TEST_CASE("bench: nanobench's JSON template") {
    const auto r = bench::parse_results(Harness::Nanobench, R"json({
      "results": [
        {"title": "benchmark", "name": "push_back", "unit": "op", "batch": 1, "median(elapsed)": 2.5e-9,
         "medianAbsolutePercentError(elapsed)": 0.02, "measurements": []},
        {"title": "benchmark", "name": "copy 1000", "unit": "byte", "batch": 1000, "median(elapsed)": 1e-6,
         "medianAbsolutePercentError(elapsed)": 0.1, "measurements": []}
      ]})json");
    REQUIRE_OK(r);
    REQUIRE(r->size() == 2);
    CHECK_EQ((*r)[0].name, "push_back");
    CHECK((*r)[0].nanoseconds > 2.49 && (*r)[0].nanoseconds < 2.51);
    CHECK((*r)[0].spread && *(*r)[0].spread > 0.049 && *(*r)[0].spread < 0.051);
    // Per batch item, as nanobench shows it.
    CHECK((*r)[1].nanoseconds > 0.99 && (*r)[1].nanoseconds < 1.01);
    CHECK_ERR(bench::parse_results(Harness::Nanobench, R"json({"results": [{"name": "x"}]})json"));
}

TEST_CASE("bench: Catch2's XML reporter") {
    const auto r = bench::parse_results(Harness::Catch2, R"json(<?xml version="1.0" encoding="UTF-8"?>
<Catch2TestRun name="bench" rng-seed="1">
  <TestCase name="vectors" tags="[bench]" filename="b.cpp" line="5">
    <BenchmarkResults name="push &amp; pop" samples="100" resamples="100000" iterations="10" clockResolution="20" estimatedDuration="1000">
      <!-- All values in nano seconds -->
      <mean value="120.5" lowerBound="119" upperBound="122" ci="0.95"/>
      <standardDeviation value="3.25" lowerBound="2" upperBound="4" ci="0.95"/>
      <outliers variance="0.1" lowMild="0" lowSevere="0" highMild="1" highSevere="0"/>
    </BenchmarkResults>
    <BenchmarkResults name="broken" samples="100" resamples="100000" iterations="1" clockResolution="20" estimatedDuration="1">
      <failed message="boom"/>
    </BenchmarkResults>
    <OverallResult success="true"/>
  </TestCase>
</Catch2TestRun>
)json");
    REQUIRE_OK(r);
    CHECK_EQ(*r, (std::vector<Measurement>{{"push & pop", 120.5, 3.25}}));
    CHECK_ERR(bench::parse_results(Harness::Catch2, "{}"));
    CHECK_ERR(bench::parse_results(Harness::None, ""));
}

TEST_CASE("bench: baselines round-trip") {
    const std::vector<Measurement> results{{"a/1", 1210.0, std::nullopt}, {"b \"quoted\"", 84000.0, 250.0}};
    const auto text = bench::write_baseline(results);
    CHECK(text.ends_with("\n"));
    const auto back = bench::read_baseline(text);
    REQUIRE_OK(back);
    CHECK_EQ(*back, results);
    CHECK_ERR(bench::read_baseline(R"json({"format": 2, "benchmarks": []})json"));
    CHECK_OK(bench::check_baseline_name("main"));
    CHECK_OK(bench::check_baseline_name("v1.2_rc-1"));
    CHECK_ERR(bench::check_baseline_name(".."));
    CHECK_ERR(bench::check_baseline_name("a/b"));
    CHECK_ERR(bench::check_baseline_name(""));
}

TEST_CASE("bench: comparing with noise, and thresholds") {
    const std::vector<Measurement> before{{"same", 100, std::nullopt},
                                          {"noisy", 100, 5.0},
                                          {"slower", 84000, std::nullopt},
                                          {"faster", 100, std::nullopt},
                                          {"gone", 1, std::nullopt}};
    const std::vector<Measurement> now{{"same", 100, std::nullopt},
                                       {"noisy", 108, 4.0},
                                       {"slower", 97300, std::nullopt},
                                       {"faster", 90, std::nullopt},
                                       {"new", 5, std::nullopt}};
    const auto rows = bench::compare(before, now);
    REQUIRE(rows.size() == 6);
    CHECK(rows[0].verdict == Verdict::Unchanged);
    CHECK(rows[1].verdict == Verdict::Noise);
    CHECK(rows[2].verdict == Verdict::Slower);
    CHECK(rows[2].change && *rows[2].change > 0.158 && *rows[2].change < 0.159);
    CHECK(rows[3].verdict == Verdict::Faster);
    CHECK(rows[4].verdict == Verdict::New);
    CHECK_EQ(rows[5].name, "gone");
    CHECK(rows[5].verdict == Verdict::Missing);
    const auto threshold = bench::parse_threshold("3%");
    REQUIRE_OK(threshold);
    CHECK(*threshold > 0.0299 && *threshold < 0.0301);
    CHECK(bench::exceeds(rows[2], *threshold));
    CHECK(!bench::exceeds(rows[1], *threshold)); // noise never fails, though it is +8%
    CHECK(!bench::exceeds(rows[3], *threshold));
    CHECK(!bench::exceeds(rows[2], 0.2));
    CHECK_OK(bench::parse_threshold("2.5"));
    CHECK_ERR(bench::parse_threshold("-1%"));
    CHECK_ERR(bench::parse_threshold("fast"));
}

TEST_CASE("bench: the comparison table and messages") {
    CHECK_EQ(bench::format_time(512), "512 ns");
    CHECK_EQ(bench::format_time(1210), "1.21 µs");
    CHECK_EQ(bench::format_time(84000), "84.0 µs");
    CHECK_EQ(bench::format_time(2.5e9), "2.50 s");
    CHECK_EQ(bench::format_time(0.5), "0.50 ns");
    CHECK_EQ(bench::format_change(-0.025), "-2.5%");
    const auto rows = bench::compare({{"parse/small", 1210, 40.0}, {"parse/large", 84000, std::nullopt}},
                                     {{"parse/small", 1180, 30.0}, {"parse/large", 97300, std::nullopt}});
    CHECK_EQ(bench::table("main", rows), "Benchmark    main        now         change\n"
                                         "parse/small  1.21 µs     1.18 µs        -2.5%   (within noise)\n"
                                         "parse/large  84.0 µs     97.3 µs       +15.8%   slower\n");
    CHECK_EQ(bench::message("parse", rows[1], "main").dump(),
             "{\"reason\":\"bench-result\",\"format_version\":1,\"bench\":\"parse\",\"name\":\"parse/large\","
             "\"nanoseconds\":97300,\"spread\":null,\"baseline\":\"main\",\"baseline_nanoseconds\":84000,"
             "\"change\":0.15833333333333333,\"verdict\":\"slower\"}");
    CHECK_EQ(bench::message("parse", bench::Row{.name = "x", .after = Measurement{"x", 5, std::nullopt}}, std::nullopt)
                 .dump(),
             "{\"reason\":\"bench-result\",\"format_version\":1,\"bench\":\"parse\",\"name\":\"x\","
             "\"nanoseconds\":5,\"spread\":null}");
}

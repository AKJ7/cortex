/**
 * @file test_timings.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Tests of `cx build --timings`: Ninja's log, attribution, traces and the report.
 */
#include "test.hpp"

#include "cx/buildsys/timings.hpp"

#include <map>
#include <string>

using namespace cx;

namespace {

constexpr std::string_view kEarlier = "# ninja log v6\n"
                                      "0\t1200\t100\tCMakeFiles/cx_app_bin.dir/src/main.cpp.o\taa\n"
                                      "1200\t1300\t101\t../debug/app\tbb\n";

timings::Attribution attribution() {
    timings::Attribution a;
    a.targets = {{"cx_app", "app"}, {"cx_app_core", "app-core"}, {"cx_test", "app"}, {"cx_fmt", "fmt"}};
    a.files = {{"app", "app"}, {"cx_fmt", "fmt"}, {"tool", "app"}};
    return a;
}

} // namespace

TEST_CASE("timings: --timings values") {
    REQUIRE_OK(timings::parse_options(""));
    CHECK(!timings::parse_options("html")->json);
    CHECK(timings::parse_options("json")->json);
    CHECK(timings::parse_options("trace")->trace);
    CHECK_ERR(timings::parse_options("csv"));
}

TEST_CASE("timings: only this run's entries of .ninja_log") {
    // Appended entries count; the earlier ones don't.
    std::string after{kEarlier};
    after += "0\t900\t200\tCMakeFiles/cx_app_bin.dir/src/main.cpp.o\tcc\n"
             "900\t950\t201\t../debug/app\tdd\n"
             "not a line\n";
    auto entries = timings::new_entries(kEarlier, after);
    REQUIRE(entries.size() == 2u);
    CHECK_EQ(entries[0].start_ms, 0);
    CHECK_EQ(entries[0].end_ms, 900);
    CHECK_EQ(entries[1].output, std::string{"../debug/app"});
    // A log Ninja rewrote (recompacted) keeps old lines as they were: still only the new ones.
    const std::string rewritten = "# ninja log v6\n1200\t1300\t101\t../debug/app\tbb\n5\t10\t300\tx.o\tee\n";
    entries = timings::new_entries(kEarlier, rewritten);
    REQUIRE(entries.size() == 1u);
    CHECK_EQ(entries[0].output, std::string{"x.o"});
    // A first build: everything.
    CHECK_EQ(timings::new_entries("", kEarlier).size(), 2u);
}

TEST_CASE("timings: outputs belong to packages") {
    const auto a = attribution();
    CHECK_EQ(timings::attribute("CMakeFiles/cx_app_bin.dir/src/main.cpp.o", a), std::string{"app"});
    // The longest prefix wins: `cx_app_core` is another package than `cx_app`.
    CHECK_EQ(timings::attribute("CMakeFiles/cx_app_core.dir/src/a.cpp.o", a), std::string{"app-core"});
    CHECK_EQ(timings::attribute("CMakeFiles/cx_test_smoke.dir/tests/smoke.cpp.o", a), std::string{"app"});
    // The Ninja backend writes objects to obj/<target>.dir/.
    CHECK_EQ(timings::attribute("obj/cx_app_core.dir/src/a.cpp.o", a), std::string{"app-core"});
    CHECK_EQ(timings::attribute("_deps/zlib/CMakeFiles/zlibstatic.dir/inflate.c.o", a), std::string{"zlib"});
    CHECK_EQ(timings::attribute("libcx_fmt.a", a), std::string{"fmt"});
    CHECK_EQ(timings::attribute("../debug/tool", a), std::string{"app"});
    CHECK_EQ(timings::attribute("build.ninja", a), std::string{"other"});
    CHECK_EQ(timings::attribute("CMakeFiles/cx_check_prepare.dir/x.o", a), std::string{"other"});
}

TEST_CASE("timings: traces are summed by header and template") {
    std::map<std::string, timings::TraceItem> headers;
    std::map<std::string, timings::TraceItem> instantiations;
    const std::string_view trace = R"({"traceEvents": [
        {"ph": "X", "name": "Source", "dur": 250000, "args": {"detail": "/usr/include/c++/vector"}},
        {"ph": "X", "name": "Source", "dur": 50000, "args": {"detail": "app/util.hpp"}},
        {"ph": "X", "name": "InstantiateFunction", "dur": 1000, "args": {"detail": "std::sort<int*>"}},
        {"ph": "X", "name": "Frontend", "dur": 900000},
        {"ph": "M", "name": "process_name", "args": {"name": "clang"}},
        {"ph": "b", "id": 0, "ts": 1000, "name": "Source", "args": {"detail": "app/b.hpp"}},
        {"ph": "b", "id": 0, "ts": 1500, "name": "Source", "args": {"detail": "app/c.hpp"}},
        {"ph": "e", "id": 0, "ts": 1700, "name": "Source"},
        {"ph": "e", "id": 0, "ts": 3000, "name": "Source"}
    ]})";
    REQUIRE_OK(timings::add_trace(trace, headers, instantiations));
    REQUIRE_OK(timings::add_trace(trace, headers, instantiations));
    const auto top = timings::slowest(headers, 1);
    REQUIRE(top.size() == 1u);
    CHECK_EQ(top[0].name, std::string{"/usr/include/c++/vector"});
    CHECK_EQ(top[0].count, std::size_t{2});
    CHECK(top[0].seconds > 0.49 && top[0].seconds < 0.51);
    CHECK_EQ(timings::slowest(instantiations, 10).size(), 1u);
    // Begin/end pairs nest: b.hpp took 2ms in all, c.hpp (inside it) 0.2ms.
    const auto all = timings::slowest(headers, 10);
    REQUIRE(all.size() == 4u);
    CHECK_EQ(all[2].name, std::string{"app/b.hpp"});
    CHECK(all[2].seconds > 0.0039 && all[2].seconds < 0.0041);
    CHECK_EQ(all[3].name, std::string{"app/c.hpp"});
    CHECK_ERR(timings::add_trace("{\"x\": 1}", headers, instantiations));
    CHECK_ERR(timings::add_trace("not json", headers, instantiations));
    CHECK_EQ(timings::trace_file("CMakeFiles/a.dir/src/main.cpp.o"),
             std::filesystem::path{"CMakeFiles/a.dir/src/main.cpp.json"});
}

TEST_CASE("timings: packages and the report") {
    timings::Report report{.profile = "debug", .jobs = 2, .total = 3.0, .phases = {}, .units = {}, .ninja = true,
                           .trace = std::nullopt};
    report.phases = {{.name = "resolve and fetch", .start = 0, .duration = 0.5},
                     {.name = "compile", .start = 1, .duration = 2}};
    report.units = {{.package = "fmt", .output = "CMakeFiles/cx_fmt.dir/a.cpp.o", .start = 1, .duration = 1.5},
                    {.package = "app", .output = "CMakeFiles/cx_app_bin.dir/main.cpp.o", .start = 1, .duration = 0.5},
                    {.package = "app", .output = "../debug/<app>", .start = 2.5, .duration = 0.25, .compile = false}};
    const auto rows = timings::packages(report);
    REQUIRE(rows.size() == 2u);
    CHECK_EQ(rows[0].package, std::string{"fmt"});
    CHECK_EQ(rows[1].units, std::size_t{2});
    CHECK(rows[1].end > 2.74 && rows[1].end < 2.76);
    const auto page = timings::html(report, "app");
    CHECK(page.starts_with("<!DOCTYPE html>"));
    CHECK(page.find("<svg") != std::string::npos);
    CHECK(page.find("resolve and fetch") != std::string::npos);
    // Output paths are escaped, and nothing is loaded from elsewhere.
    CHECK(page.find("../debug/&lt;app&gt;") != std::string::npos);
    CHECK(page.find("<script") == std::string::npos);
    CHECK(page.find("http") == std::string::npos);
    CHECK_EQ(page, timings::html(report, "app"));
    // Without Ninja there are phases only, and the page says why.
    report.ninja = false;
    report.units.clear();
    CHECK(timings::html(report, "app").find("isn't Ninja's") != std::string::npos);
}

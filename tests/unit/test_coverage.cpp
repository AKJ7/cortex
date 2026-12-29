/**
 * @file test_coverage.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Tests for coverage: reading llvm-cov's lcov and gcov's JSON, and the reports.
 */
#include "test.hpp"

#include "cx/commands/coverage.hpp"

#include <cstdint>
#include <map>
#include <string>
#include <string_view>

using namespace cx;

namespace {

// What `llvm-cov export -format=lcov` prints for one covered and one uncovered function.
constexpr std::string_view kLlvmLcov = R"(SF:/p/src/a.cpp
FN:1,_Z7coveredi
FN:2,_Z9uncoveredv
FNDA:1,_Z7coveredi
FNDA:0,_Z9uncoveredv
FNF:2
FNH:1
DA:1,1
DA:2,0
BRDA:1,0,0,1
BRDA:1,0,1,0
BRF:2
BRH:1
LF:2
LH:1
end_of_record
SF:/p/tests/t.cpp
FN:2,main
FNDA:1,main
DA:2,1
end_of_record
)";

// `gcov --json-format --stdout --branch-probabilities` for the same code: one document per line.
constexpr std::string_view kGcovJson =
    R"json({"format_version": "2", "current_working_directory": "/p/build", "data_file": "a.gcda", "files": [{"file": "/p/src/a.cpp", "functions": [{"name": "_Z7coveredi", "demangled_name": "covered(int)", "start_line": 1, "execution_count": 1}, {"name": "_Z9uncoveredv", "demangled_name": "uncovered()", "start_line": 2, "execution_count": 0}], "lines": [{"line_number": 1, "count": 1, "branches": [{"count": 1, "throw": false, "fallthrough": true}, {"count": 0, "throw": false, "fallthrough": false}, {"count": 0, "throw": true, "fallthrough": false}]}, {"line_number": 2, "count": 0, "branches": []}]}]}
{"format_version": "2", "current_working_directory": "/p/build", "data_file": "b.gcda", "files": [{"file": "../src/a.cpp", "functions": [{"name": "_Z7coveredi", "demangled_name": "covered(int)", "start_line": 1, "execution_count": 2}], "lines": [{"line_number": 1, "count": 2, "branches": []}]}]}
)json";

} // namespace

TEST_CASE("coverage: reading llvm-cov's lcov") {
    const auto report = coverage::parse_lcov(kLlvmLcov);
    REQUIRE_OK(report);
    REQUIRE(report->files.size() == 2u);
    REQUIRE(report->files.contains("/p/src/a.cpp"));
    const auto& a = report->files.find("/p/src/a.cpp")->second;
    CHECK_EQ(a.lines.size(), 2u);
    REQUIRE(a.functions.contains("_Z9uncoveredv"));
    CHECK_EQ(a.functions.find("_Z9uncoveredv")->second.line, 2u);
    const auto t = coverage::totals(*report);
    CHECK_EQ(t.lines.covered, 2u);
    CHECK_EQ(t.lines.total, 3u);
    CHECK_EQ(t.functions.percent(), "66.7%");
    CHECK_EQ(t.branches.percent(), "50.0%");
    CHECK_ERR(coverage::parse_lcov("SF:/x\nDA:one,1\n"));
}

TEST_CASE("coverage: reading gcov's JSON, merged across programs") {
    const auto report = coverage::parse_gcov_json(kGcovJson);
    REQUIRE_OK(report);
    REQUIRE(report->files.size() == 1u); // "../src/a.cpp" from /p/build is the same file
    REQUIRE(report->files.contains("/p/src/a.cpp"));
    const auto& a = report->files.find("/p/src/a.cpp")->second;
    CHECK(a.lines == std::map<unsigned, std::uint64_t>{{1, 3}, {2, 0}});
    REQUIRE(a.functions.contains("covered(int)"));
    CHECK_EQ(a.functions.find("covered(int)")->second.count, 3u);
    CHECK_EQ(a.branches.size(), 2u); // the exception edge is left out
    const auto t = coverage::totals(*report);
    CHECK_EQ(t.functions.percent(), "50.0%");
    CHECK_EQ(t.branches.covered, 1u);
    CHECK_ERR(coverage::parse_gcov_json("{not json\n"));
}

TEST_CASE("coverage: lcov, Cobertura and the summary (exact text)") {
    auto report = coverage::parse_lcov(kLlvmLcov);
    REQUIRE_OK(report);
    const auto own = coverage::filter(
        *report, [](const std::filesystem::path& p) { return p.generic_string().starts_with("/p/src/"); });
    CHECK_EQ(coverage::to_lcov(own), std::string_view{R"(TN:
SF:/p/src/a.cpp
FN:1,_Z7coveredi
FN:2,_Z9uncoveredv
FNDA:1,_Z7coveredi
FNDA:0,_Z9uncoveredv
FNF:2
FNH:1
BRDA:1,0,0,1
BRDA:1,0,1,0
BRF:2
BRH:1
DA:1,1
DA:2,0
LF:2
LH:1
end_of_record
)"});
    // Reading what cx writes gives the same report.
    const auto again = coverage::parse_lcov(coverage::to_lcov(own));
    REQUIRE_OK(again);
    CHECK_EQ(coverage::to_lcov(*again), coverage::to_lcov(own));
    CHECK_EQ(coverage::to_cobertura(own, "/p", "1.2.0"), std::string_view{R"xml(<?xml version="1.0" ?>
<!DOCTYPE coverage SYSTEM "http://cobertura.sourceforge.net/xml/coverage-04.dtd">
<coverage line-rate="0.5000" branch-rate="0.5000" lines-covered="1" lines-valid="2" branches-covered="1" branches-valid="2" complexity="0" version="cx 1.2.0" timestamp="0">
  <sources>
    <source>/p</source>
  </sources>
  <packages>
    <package name="src" line-rate="0.5000" branch-rate="0.5000" complexity="0">
      <classes>
        <class name="a.cpp" filename="src/a.cpp" line-rate="0.5000" branch-rate="0.5000" complexity="0">
          <methods>
            <method name="_Z7coveredi" signature="" line-rate="1.0000" branch-rate="1.0000" complexity="0">
              <lines>
                <line number="1" hits="1"/>
              </lines>
            </method>
            <method name="_Z9uncoveredv" signature="" line-rate="0.0000" branch-rate="1.0000" complexity="0">
              <lines>
                <line number="2" hits="0"/>
              </lines>
            </method>
          </methods>
          <lines>
            <line number="1" hits="1" branch="true" condition-coverage="50% (1/2)"/>
            <line number="2" hits="0" branch="false"/>
          </lines>
        </class>
      </classes>
    </package>
  </packages>
</coverage>
)xml"});
    const auto lines = coverage::summary(*report, "/p");
    REQUIRE(lines.size() == 3u);
    CHECK_EQ(lines[0], "lines 66.7% (2/3)  functions 66.7% (2/3)  branches 50.0% (1/2)");
    CHECK_EQ(lines[1], "src/a.cpp     50.0% (1/2)");
    CHECK_EQ(lines[2], "tests/t.cpp  100.0% (1/1)");
    CHECK_EQ(coverage::summary(coverage::Report{}, "/p")[0], "lines -  functions -  branches -");
}

TEST_CASE("coverage: what the build says about its compiler") {
    const auto info = coverage::parse_build_info("backend=gcc\ncompiler=/usr/bin/g++\nversion=15.2.0\n");
    REQUIRE_OK(info);
    CHECK(info->backend == coverage::Backend::Gcc);
    CHECK_EQ(info->compiler.generic_string(), "/usr/bin/g++");
    CHECK_EQ(info->version, "15.2.0");
    // As CMake writes it on Windows.
    const auto crlf = coverage::parse_build_info("backend=gcc\r\ncompiler=C:/mingw64/bin/g++.exe\r\nversion=15.2.0\r\n");
    REQUIRE_OK(crlf);
    CHECK(crlf->backend == coverage::Backend::Gcc);
    CHECK_EQ(crlf->version, std::string{"15.2.0"});
    CHECK_ERR(coverage::parse_build_info("backend=msvc\n"));
    CHECK_ERR(coverage::parse_build_info("compiler=x\n"));
    CHECK(coverage::profile_pattern("/t/profiles").ends_with("%p-%m.profraw"));
}

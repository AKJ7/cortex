#include "test.hpp"

#include "cx/commands/test_runner.hpp"

#include <string>
#include <vector>

using namespace cx;
using test_runner::Event;
using test_runner::Outcome;

TEST_CASE("test runner: regex escaping") {
    CHECK_EQ(test_runner::escape_regex("core/parser"), std::string{"core/parser"});
    CHECK_EQ(test_runner::escape_regex("a.b+c(d)[e]^$|*?\\"),
             std::string{"a\\.b\\+c\\(d\\)\\[e\\]\\^\\$\\|\\*\\?\\\\"});
    CHECK_EQ(test_runner::names_regex({"core/a.b", "cli/ok"}), std::string{"^(core/a\\.b|cli/ok)$"});
}

TEST_CASE("test runner: parsing ctest -N") {
    const auto names = test_runner::parse_list("Test project /work/target/debug/build\n"
                                               "  Test  #1: core/parser\n"
                                               "  Test  #2: cli/ok\n"
                                               "  Test #10: last\n"
                                               "\n"
                                               "Total Tests: 3\n");
    CHECK_EQ(names, (std::vector<std::string>{"core/parser", "cli/ok", "last"}));
    CHECK(test_runner::parse_list("No tests were found!!!\n").empty());
}

TEST_CASE("test runner: selecting tests") {
    const std::vector<std::string> plain{"parser", "parser_fuzz", "lexer"};
    auto r = test_runner::select(plain, {.filter = "parser"});
    REQUIRE_OK(r);
    CHECK_EQ(*r, (std::vector<std::string>{"parser", "parser_fuzz"}));
    r = test_runner::select(plain, {.filter = "parser", .exact = true});
    REQUIRE_OK(r);
    CHECK_EQ(*r, std::vector<std::string>{"parser"});
    r = test_runner::select(plain, {.tests = {"lexer", "parser"}});
    REQUIRE_OK(r);
    CHECK_EQ(*r, (std::vector<std::string>{"parser", "lexer"}));
    r = test_runner::select(plain, {});
    REQUIRE_OK(r);
    CHECK_EQ(r->size(), std::size_t{3});

    auto none = test_runner::select(plain, {.filter = "xyz"});
    REQUIRE(!none);
    CHECK_EQ(none.error().message(), std::string{"no test matches `xyz` (tests: parser, parser_fuzz, lexer)"});
    auto unknown = test_runner::select(plain, {.tests = {"pars"}});
    REQUIRE(!unknown);
    CHECK(unknown.error().message().starts_with("no test program named `pars`"));

    // A workspace: inside a member, its tests by stem; at the root, whole names or stems.
    const std::vector<std::string> ws{"core/parser", "core/lexer", "cli/parser_cli"};
    r = test_runner::select(ws, {.filter = "parser", .member = "core"});
    REQUIRE_OK(r);
    CHECK_EQ(*r, std::vector<std::string>{"core/parser"});
    r = test_runner::select(ws, {.member = "core"});
    REQUIRE_OK(r);
    CHECK_EQ(*r, (std::vector<std::string>{"core/parser", "core/lexer"}));
    // "core" is part of the name at the root, but not of the stems inside the member.
    r = test_runner::select(ws, {.filter = "core/"});
    REQUIRE_OK(r);
    CHECK_EQ(r->size(), std::size_t{2});
    CHECK_ERR(test_runner::select(ws, {.filter = "core", .member = "core"}));
    r = test_runner::select(ws, {.tests = {"parser_cli"}});
    REQUIRE_OK(r);
    CHECK_EQ(*r, std::vector<std::string>{"cli/parser_cli"});
    r = test_runner::select(ws, {.filter = "core/lexer", .exact = true});
    REQUIRE_OK(r);
    CHECK_EQ(*r, std::vector<std::string>{"core/lexer"});
}

TEST_CASE("test runner: parsing ctest's progress lines") {
    auto started = test_runner::parse_line("    Start  3: core/parser");
    REQUIRE(started.has_value());
    CHECK(started->kind == Event::Kind::Started);
    CHECK_EQ(started->name, std::string{"core/parser"});

    auto passed = test_runner::parse_line(" 1/14 Test  #3: core/parser ......................   Passed    0.42 sec");
    REQUIRE(passed.has_value());
    CHECK(passed->kind == Event::Kind::Finished);
    CHECK_EQ(passed->name, std::string{"core/parser"});
    CHECK(passed->outcome == Outcome::Passed);
    CHECK(passed->duration > 0.41 && passed->duration < 0.43);

    auto failed = test_runner::parse_line("2/5 Test #2: core/bad .........................***Failed    0.00 sec");
    REQUIRE(failed.has_value());
    CHECK(failed->outcome == Outcome::Failed);

    auto timeout = test_runner::parse_line("4/5 Test #4: slow .............................***Timeout   1.01 sec");
    REQUIRE(timeout.has_value());
    CHECK(timeout->outcome == Outcome::Timeout);
    CHECK(timeout->duration > 1.0);

    auto crashed = test_runner::parse_line("3/5 Test #3: seg ...***Exception: SegFault  0.01 sec");
    REQUIRE(crashed.has_value());
    CHECK(crashed->outcome == Outcome::Failed);
    CHECK_EQ(crashed->detail, std::string{"SegFault"});

    auto missing = test_runner::parse_line("5/5 Test #5: missing ..........................***Not Run   0.00 sec");
    REQUIRE(missing.has_value());
    CHECK(missing->outcome == Outcome::NotRun);
    auto disabled = test_runner::parse_line("1/1 Test #1: off ...***Not Run (Disabled)   0.00 sec");
    REQUIRE(disabled.has_value());
    CHECK(disabled->outcome == Outcome::Skipped);
    auto skipped = test_runner::parse_line("1/1 Test #1: maybe ....   ***Skipped   0.00 sec");
    REQUIRE(skipped.has_value());
    CHECK(skipped->outcome == Outcome::Skipped);

    CHECK(!test_runner::parse_line("boom output").has_value());
    CHECK(!test_runner::parse_line("20% tests passed, 4 tests failed out of 5").has_value());
    CHECK(!test_runner::parse_line("\t  2 - core/bad (Failed)").has_value());
    CHECK(!test_runner::parse_line("Total Test time (real) =   2.04 sec").has_value());
}

TEST_CASE("test runner: collecting output in chunks") {
    test_runner::Collector c;
    auto events = c.feed("    Start 1: a\n1/2 Test #1: a ...   Pas");
    CHECK_EQ(events.size(), std::size_t{1});
    events = c.feed("sed    0.10 sec\n    Start 2: b\n2/2 Test #2: b ...***Failed  0.20 sec");
    CHECK_EQ(events.size(), std::size_t{2});
    events = c.finish();
    REQUIRE(events.size() == 1);
    CHECK(events[0].outcome == Outcome::Failed);
    CHECK_EQ(c.finished().size(), std::size_t{2});
    // ANSI escapes are ignored.
    test_runner::Collector colored;
    events = colored.feed("1/1 Test #1: a ...\x1b[32m   Passed\x1b[0m    0.10 sec\n");
    REQUIRE(events.size() == 1);
    CHECK(events[0].outcome == Outcome::Passed);
}

TEST_CASE("test runner: summary and messages") {
    const std::vector<Event> finished{
        {.kind = Event::Kind::Finished, .name = "core/a", .outcome = Outcome::Passed, .duration = 0.1},
        {.kind = Event::Kind::Finished, .name = "core/parser", .outcome = Outcome::Failed, .duration = 0.4},
        {.kind = Event::Kind::Finished, .name = "net/http", .outcome = Outcome::Timeout, .duration = 1},
        {.kind = Event::Kind::Finished, .name = "net/gone", .outcome = Outcome::NotRun},
    };
    CHECK_EQ(test_runner::summary(finished, 6),
             std::string{"1 passed, 2 failed (core/parser, net/gone: not run), 1 timed out (net/http), 2 not run"});
    CHECK_EQ(test_runner::summary({finished[0]}, 1), std::string{"1 passed"});
    CHECK_EQ(test_runner::message(finished[1]).dump(),
             std::string{R"({"reason":"test-finished","format_version":1,"name":"core/parser","outcome":"failed",)"
                         R"("duration":0.4})"});
    CHECK_EQ(test_runner::message({.kind = Event::Kind::Started, .name = "core/a"}).dump(),
             std::string{R"({"reason":"test-started","format_version":1,"name":"core/a"})"});
}

TEST_CASE("test runner: test cases with spaces in their names (roadmap 58)") {
    const auto names = test_runner::parse_list("  Test  #1: unit/manifest: [test] timeout\n"
                                               "  Test  #2: unit/why: the shortest path\n");
    CHECK_EQ(names, (std::vector<std::string>{"unit/manifest: [test] timeout", "unit/why: the shortest path"}));
    const auto started = test_runner::parse_line("    Start  2: unit/why: the shortest path");
    REQUIRE(started.has_value());
    CHECK_EQ(started->name, "unit/why: the shortest path");
    const auto finished =
        test_runner::parse_line("2/2 Test  #2: unit/why: the shortest path ......***Failed    0.02 sec", names);
    REQUIRE(finished.has_value());
    CHECK_EQ(finished->name, "unit/why: the shortest path");
    CHECK(finished->outcome == Outcome::Failed);
    CHECK(finished->duration > 0.019 && finished->duration < 0.021);
    // The longest known name wins over a shorter one it starts with.
    const auto longest = test_runner::parse_line("1/2 Test  #1: a b c ....   Passed    0.01 sec", {"a b", "a b c"});
    REQUIRE(longest.has_value());
    CHECK_EQ(longest->name, "a b c");
    test_runner::Collector collector{names};
    (void)collector.feed("1/2 Test  #1: unit/manifest: [test] timeout ...   Passed    0.01 sec\n");
    REQUIRE(collector.finished().size() == 1);
    CHECK_EQ(collector.finished()[0].name, "unit/manifest: [test] timeout");
}

TEST_CASE("test runner: selecting test cases by program (roadmap 58)") {
    const std::vector<std::string> all{"unit/manifest: x", "unit/why: y", "smoke", "units"};
    auto r = test_runner::select(all, {.tests = {"unit"}, .programs = {"unit"}});
    REQUIRE_OK(r);
    CHECK_EQ(*r, (std::vector<std::string>{"unit/manifest: x", "unit/why: y"}));
    r = test_runner::select(all, {.filter = "why"});
    REQUIRE_OK(r);
    CHECK_EQ(*r, std::vector<std::string>{"unit/why: y"});
    r = test_runner::select(all, {.filter = "unit/why: y", .exact = true});
    REQUIRE_OK(r);
    CHECK_EQ(*r, std::vector<std::string>{"unit/why: y"});
    // Without the program list, `unit` names no test.
    CHECK_ERR(test_runner::select(all, {.tests = {"unit"}}));
    // In a workspace: <member>/<program>/<case>, matched inside the member without `<member>/`.
    const std::vector<std::string> ws{"core/unit/a", "core/unit/b", "cli/unit/a"};
    r = test_runner::select(ws, {.tests = {"unit"}, .member = "core", .programs = {"core/unit", "cli/unit"}});
    REQUIRE_OK(r);
    CHECK_EQ(*r, (std::vector<std::string>{"core/unit/a", "core/unit/b"}));
    r = test_runner::select(ws, {.tests = {"cli/unit"}, .programs = {"core/unit", "cli/unit"}});
    REQUIRE_OK(r);
    CHECK_EQ(*r, std::vector<std::string>{"cli/unit/a"});
}

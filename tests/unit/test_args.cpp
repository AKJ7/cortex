#include "test.hpp"

#include "cx/cli/args.hpp"

using namespace cx;

namespace {
const args::Command kRun{
    "run",
    "Run",
    {},
    {{"release", 'r', "", "release"}, {"jobs", 'j', "N", "jobs"}, {"target", 0, "T", "target", true}},
    "program args",
};

Result<args::Matches> parse(std::vector<std::string> argv) { return args::parse(kRun, argv); }
} // namespace

TEST_CASE("args: flags and values") {
    const auto m = parse({"-r", "--jobs=4", "--target", "a", "--target", "b"});
    REQUIRE_OK(m);
    CHECK(m->flag("release"));
    CHECK_EQ(m->value("jobs").value_or(""), "4");
    CHECK_EQ(m->values("target").size(), 2u);
}

TEST_CASE("args: short option with attached value") {
    const auto m = parse({"-j8"});
    REQUIRE_OK(m);
    CHECK_EQ(m->value("jobs").value_or(""), "8");
}

TEST_CASE("args: trailing arguments") {
    const auto m = parse({"-r", "--", "--not-a-flag", "x"});
    REQUIRE_OK(m);
    REQUIRE(m->trailing().size() == 2u);
    CHECK_EQ(m->trailing()[0], "--not-a-flag");
    const auto implicit = parse({"hello", "--world"});
    REQUIRE_OK(implicit);
    CHECK_EQ(implicit->trailing().size(), 2u);
}

TEST_CASE("args: errors") {
    CHECK_ERR(parse({"--nope"}));
    CHECK_ERR(parse({"--jobs"}));
    CHECK_ERR(parse({"--release=yes"}));
    CHECK_ERR(parse({"-j", "1", "-j", "2"}));
}

TEST_CASE("args: options whose value may be left out") {
    const args::Command run{"run", "Run", {}, {{"example", 0, "NAME", "example", true, true}}, "program args"};
    const auto parse_run = [&](std::vector<std::string> argv) { return args::parse(run, argv); };
    auto named = parse_run({"--example", "wc", "--", "x"});
    REQUIRE_OK(named);
    CHECK_EQ(named->value("example"), std::optional<std::string>{"wc"});
    CHECK_EQ(named->trailing(), std::vector<std::string>{"x"});
    // Without a value (at the end, or before another option or `--`): present and empty.
    for (const auto& argv : {std::vector<std::string>{"--example"}, std::vector<std::string>{"--example", "--"},
                             std::vector<std::string>{"--example", "--example", "a"}}) {
        auto bare = parse_run(argv);
        REQUIRE_OK(bare);
        CHECK(bare->flag("example"));
        CHECK_EQ(bare->values("example").front(), std::string{});
    }
    // Repeatable, and `--example=` works too.
    auto both = parse_run({"--example", "a", "--example=b"});
    REQUIRE_OK(both);
    CHECK_EQ(both->values("example"), (std::vector<std::string>{"a", "b"}));
    // Help shows the value as optional.
    CHECK(args::help(run).contains("--example [<NAME>]"));
}


/**
 * @file test_profile.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Tests for resolving profiles.
 */
#include "test.hpp"

#include "cx/project/manifest.hpp"
#include "cx/project/profile.hpp"
#include "cx/support/fs.hpp"

#include <filesystem>
#include <random>

using namespace cx;

namespace {

struct TempDir {
    std::filesystem::path path;
    TempDir() {
        std::random_device rd;
        std::error_code ec;
        path = std::filesystem::temp_directory_path(ec) / std::format("cx-test-{:x}", rd());
        (void)fs::create_directories(path);
    }
    ~TempDir() { (void)fs::remove_all(path); }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
};

Result<Manifest> load(const TempDir& dir, std::string_view profiles) {
    return fs::write_file(dir.path / "cx.toml", std::format("[package]\nname = \"p\"\n{}", profiles)).and_then([&] {
        return load_manifest(dir.path);
    });
}

} // namespace

TEST_CASE("profile: built-in profiles") {
    TempDir dir;
    const auto m = load(dir, "");
    REQUIRE_OK(m);
    const auto debug = resolve_profile(*m, "debug");
    REQUIRE_OK(debug);
    CHECK_EQ(debug->cmake_build_type(), "Debug");
    CHECK_EQ(debug->opt_level, "0");
    CHECK(debug->debug);
    CHECK(!debug->overrides_opt_level());
    CHECK(!debug->overrides_debug());
    const auto release = resolve_profile(*m, "release");
    REQUIRE_OK(release);
    CHECK_EQ(release->cmake_build_type(), "Release");
    CHECK(!release->debug);
    CHECK_EQ(release->describe(), "optimized");
    CHECK_ERR(resolve_profile(*m, "asan"));
}

TEST_CASE("profile: inheritance") {
    TempDir dir;
    const auto m = load(dir, R"(
[profile.release]
lto = true
flags = ["-fA"]

[profile.profiling]
inherits = "release"
debug = true
flags = ["-fB"]

[profile.deep]
inherits = "profiling"
opt-level = "s"
sanitizers = ["address", "undefined"]
defines = ["DEEP=1"]
)");
    REQUIRE_OK(m);
    const auto p = resolve_profile(*m, "deep");
    REQUIRE_OK(p);
    CHECK_EQ(p->name, "deep");
    CHECK(p->optimized_base);
    CHECK(p->lto);
    CHECK(p->debug);
    CHECK(p->overrides_debug());
    CHECK_EQ(p->opt_level, "s");
    CHECK(p->overrides_opt_level());
    CHECK(p->flags == std::vector<std::string>{"-fA", "-fB"});
    CHECK(p->sanitizers == std::vector<std::string>{"address", "undefined"});
    CHECK(p->defines == std::vector<std::string>{"DEEP=1"});
    CHECK_EQ(p->describe(), "optimized + debuginfo + lto + address + undefined");
}

TEST_CASE("profile: opt-level as a number") {
    TempDir dir;
    const auto m = load(dir, "[profile.fast]\ninherits = \"debug\"\nopt-level = 2\n");
    REQUIRE_OK(m);
    const auto p = resolve_profile(*m, "fast");
    REQUIRE_OK(p);
    CHECK_EQ(p->opt_level, "2");
    CHECK_EQ(p->cmake_build_type(), "Debug");
}

TEST_CASE("profile: invalid profiles") {
    TempDir dir;
    // Cycles and missing parents are found when the manifest is loaded.
    const auto cycle = load(dir, "[profile.a]\ninherits = \"b\"\n[profile.b]\ninherits = \"a\"\n");
    REQUIRE(!cycle);
    CHECK(cycle.error().message().find("inherits from itself") != std::string::npos);
    CHECK_ERR(load(dir, "[profile.a]\ninherits = \"nope\"\n"));
    CHECK_ERR(load(dir, "[profile.a]\nopt-level = 1\n"));        // no inherits
    CHECK_ERR(load(dir, "[profile.release]\ninherits = \"debug\"\n"));
    CHECK_ERR(load(dir, "[profile.a]\ninherits = \"debug\"\nopt-level = 4\n"));
    CHECK_ERR(load(dir, "[profile.a]\ninherits = \"debug\"\nsanitizers = [\"bogus\"]\n"));
    CHECK_ERR(load(dir, "[profile.a]\ninherits = \"debug\"\nsanitizers = [\"address\", \"thread\"]\n"));
    CHECK_ERR(load(dir, "[profile.cx]\ninherits = \"debug\"\n"));
    CHECK_ERR(load(dir, "[profile.a]\ninherits = \"debug\"\nlto = \"yes\"\n"));
    // Unknown keys are only warnings.
    CHECK_OK(load(dir, "[profile.a]\ninherits = \"debug\"\nturbo = true\n"));
}

TEST_CASE("profile: the coverage and fuzz profiles") {
    TempDir dir;
    const auto m = load(dir, "[profile.cov-fast]\ninherits = \"coverage\"\nopt-level = \"1\"\n"
                             "[profile.fuzz]\nsanitizers = [\"address\"]\n");
    REQUIRE_OK(m);
    const auto coverage = resolve_profile(*m, "coverage");
    REQUIRE_OK(coverage);
    CHECK(coverage->coverage);
    CHECK(!coverage->fuzz);
    CHECK(!coverage->optimized_base);
    CHECK_EQ(coverage->opt_level, "0");
    CHECK_EQ(coverage->describe(), "unoptimized + debuginfo + coverage");
    const auto derived = resolve_profile(*m, "cov-fast");
    REQUIRE_OK(derived);
    CHECK(derived->coverage);
    CHECK_EQ(derived->opt_level, "1");
    // [profile.fuzz] adjusts the built-in one, which needs no `inherits`.
    const auto fuzz = resolve_profile(*m, "fuzz");
    REQUIRE_OK(fuzz);
    CHECK(fuzz->fuzz);
    CHECK_EQ(fuzz->opt_level, "1");
    CHECK(fuzz->sanitizers == std::vector<std::string>{"address"});
    TempDir plain;
    const auto defaults = load(plain, "");
    REQUIRE_OK(defaults);
    const auto builtin_fuzz = resolve_profile(*defaults, "fuzz");
    REQUIRE_OK(builtin_fuzz);
    CHECK(builtin_fuzz->sanitizers == std::vector<std::string>{"address", "undefined"});
    CHECK(!resolve_profile(*defaults, "debug")->coverage);
    CHECK(is_builtin_profile("coverage"));
    CHECK(!is_builtin_profile("bench"));
}

TEST_CASE("profile: unity builds") {
    TempDir dir;
    const auto m = load(dir, "[build]\nunity = true\nprecompiled-headers = [\"<vector>\"]\n"
                             "[profile.ci]\ninherits = \"release\"\nunity-batch-size = 16\n"
                             "[profile.dev]\ninherits = \"debug\"\nunity = false\n");
    REQUIRE_OK(m);
    CHECK(m->build.precompiled_headers == std::vector<std::string>{"<vector>"});
    const auto debug = resolve_profile(*m, "debug");
    REQUIRE_OK(debug);
    CHECK(debug->unity); // [build] unity is every profile's default
    CHECK_EQ(debug->unity_batch_size, 0);
    const auto ci = resolve_profile(*m, "ci");
    REQUIRE_OK(ci);
    CHECK(ci->unity);
    CHECK_EQ(ci->unity_batch_size, 16);
    CHECK_EQ(ci->describe(), "optimized + unity");
    const auto dev = resolve_profile(*m, "dev");
    REQUIRE_OK(dev);
    CHECK(!dev->unity);
    TempDir bad;
    CHECK_ERR(load(bad, "[profile.x]\ninherits = \"debug\"\nunity-batch-size = 0\n"));
    TempDir wrong_type;
    CHECK_ERR(load(wrong_type, "[build]\nunity = \"yes\"\n"));
    TempDir missing;
    CHECK_ERR(load(missing, "[build]\nprecompiled-headers = [\"src/nope.hpp\"]\n"));
}

TEST_CASE("profile: reproducible is inherited") {
    TempDir dir;
    auto m = load(dir, "[profile.release]\nreproducible = true\n[profile.dist]\ninherits = \"release\"\n");
    REQUIRE_OK(m);
    auto dist = resolve_profile(*m, "dist");
    REQUIRE_OK(dist);
    CHECK(dist->reproducible);
    CHECK(dist->describe().contains("reproducible"));
    auto debug = resolve_profile(*m, "debug");
    REQUIRE_OK(debug);
    CHECK(!debug->reproducible);
    CHECK_EQ(needed_cx_version(*m).second, std::string{"profile.<name>.reproducible"});
    CHECK_ERR(load(dir, "[profile.release]\nreproducible = \"yes\"\n"));
}

TEST_CASE("profile: standard raises package.standard, never lowers it") {
    TempDir dir;
    auto m = load(dir, "standard = 20\n[profile.cxx23]\ninherits = \"debug\"\nstandard = 23\n"
                       "[profile.cxx23-opt]\ninherits = \"cxx23\"\nopt-level = 2\n");
    REQUIRE_OK(m);
    auto cxx23 = resolve_profile(*m, "cxx23-opt");
    REQUIRE_OK(cxx23);
    REQUIRE(cxx23->standard.has_value());
    CHECK_EQ(*cxx23->standard, 23);
    CHECK_EQ(cxx23->standard_section, std::string{"cxx23"});
    CHECK_EQ(needed_cx_version(*m).second, std::string{"profile.<name>.standard"});
    auto debug = resolve_profile(*m, "debug");
    REQUIRE_OK(debug);
    CHECK(!debug->standard.has_value());

    Manifest member = *m;
    REQUIRE_OK(apply_profile_standard(member, *cxx23));
    CHECK_EQ(member.standard, 23);
    CHECK_EQ(member.standard_profile, std::optional<std::string>{"cxx23"});
    // Without a profile standard, the member keeps its own.
    Manifest unchanged = *m;
    REQUIRE_OK(apply_profile_standard(unchanged, *debug));
    CHECK_EQ(unchanged.standard, 20);
    CHECK(!unchanged.standard_profile);

    // Lower than package.standard, or no standard of the language: errors when cx.toml is read.
    const auto lower = load(dir, "standard = 20\n[profile.old]\ninherits = \"debug\"\nstandard = 17\n");
    REQUIRE(!lower);
    CHECK(lower.error().message().contains("only raise the standard"));
    CHECK_ERR(load(dir, "[profile.x]\ninherits = \"debug\"\nstandard = 22\n"));
    CHECK_ERR(load(dir, "language = \"c\"\n[profile.x]\ninherits = \"debug\"\nstandard = 26\n"));
    // C's years wrap: C23 is newer than C99.
    CHECK_OK(load(dir, "language = \"c\"\nstandard = 99\n[profile.x]\ninherits = \"debug\"\nstandard = 23\n"));
    CHECK_OK(load(dir, "[profile.x]\ninherits = \"debug\"\nstandard = \"c++26\"\n"));
}

TEST_CASE("profile: c-flags and cxx-flags add up through `inherits`") {
    TempDir dir;
    const auto m = load(dir, "[profile.debug]\nc-flags = [\"-fC\"]\ncxx-flags = [\"-fX\"]\n"
                             "[profile.mine]\ninherits = \"debug\"\ncxx-flags = [\"-fY\"]\n");
    REQUIRE_OK(m);
    const auto p = resolve_profile(*m, "mine");
    REQUIRE_OK(p);
    CHECK(p->c_flags == std::vector<std::string>{"-fC"});
    CHECK(p->cxx_flags == std::vector<std::string>{"-fX", "-fY"});
    CHECK(p->flags.empty());
    CHECK_ERR(load(dir, "[profile.debug]\nc-flags = \"-fC\"\n"));
}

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

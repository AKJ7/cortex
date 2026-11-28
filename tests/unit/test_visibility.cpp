#include "test.hpp"

#include "cx/buildsys/visibility.hpp"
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

} // namespace

TEST_CASE("visibility: include lines") {
    const auto found = visibility::includes_in("#include <fmt/core.h>\n"
                                               "  #  include \"local.hpp\"\n"
                                               "#include_next <stdlib.h>\n"
                                               "#include MACRO\n"
                                               "// #include <commented.h> is still read; that's fine\n"
                                               "#define X 1\n"
                                               "#include <zlib.h>\r\n");
    REQUIRE(found.size() == 3);
    CHECK_EQ(found[0], "fmt/core.h");
    CHECK_EQ(found[1], "local.hpp");
    CHECK_EQ(found[2], "zlib.h");
}

TEST_CASE("visibility: which dependency a header belongs to") {
    const visibility::DependencyHeaders fmt{.name = "fmt", .include_dirs = {}, .aliases = {}};
    CHECK(visibility::belongs_to("fmt/core.h", fmt));
    CHECK(visibility::belongs_to("FMT/core.h", fmt));
    CHECK(!visibility::belongs_to("format/core.h", fmt));
    CHECK(!visibility::belongs_to("vector", fmt));

    const visibility::DependencyHeaders dashed{.name = "my-lib", .include_dirs = {}, .aliases = {}};
    CHECK(visibility::belongs_to("my_lib/a.hpp", dashed));
    CHECK(visibility::belongs_to("my-lib/a.hpp", dashed));

    const visibility::DependencyHeaders zlib{.name = "zlib", .include_dirs = {}, .aliases = {"ZLIB"}};
    CHECK(visibility::belongs_to("zlib.h", zlib));

    TempDir dir;
    (void)fs::write_file(dir.path / "include" / "other_name.h", "");
    const visibility::DependencyHeaders by_file{.name = "x", .include_dirs = {dir.path / "include"}, .aliases = {}};
    CHECK(visibility::belongs_to("other_name.h", by_file));
    CHECK(!visibility::belongs_to("../include/other_name.h", by_file));
}

TEST_CASE("visibility: scanning public headers") {
    TempDir dir;
    (void)fs::write_file(dir.path / "include" / "p" / "b.hpp", "#include <fmt/core.h>\n");
    (void)fs::write_file(dir.path / "include" / "p" / "a.hpp", "#include \"b.hpp\"\n");
    const auto includes = visibility::public_includes(dir.path / "include");
    REQUIRE_OK(includes);
    REQUIRE(includes->size() == 2);
    CHECK_EQ((*includes)[0].header, "p/a.hpp");
    CHECK_EQ((*includes)[1].path, "fmt/core.h");
    const auto none = visibility::public_includes(dir.path / "missing");
    REQUIRE_OK(none);
    CHECK(none->empty());
}

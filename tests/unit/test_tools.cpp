#include "test.hpp"

#include "cx/commands/tools.hpp"
#include "cx/project/layout.hpp"
#include "cx/project/manifest.hpp"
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
        path = std::filesystem::weakly_canonical(std::filesystem::temp_directory_path(ec), ec) /
               std::format("cx-test-{:x}", rd());
        (void)fs::create_directories(path);
    }
    ~TempDir() { (void)fs::remove_all(path); }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
};

} // namespace

TEST_CASE("tools: only the package's own files") {
    TempDir dir;
    for (const auto* f : {"include/p/p.hpp", "src/p.cpp", "src/detail.h", "tests/t.cpp", "examples/e.cpp",
                          "tools/gen.cpp", "README.md", "target/debug/build/x.cpp", "third_party/dep.cpp"}) {
        (void)fs::write_file(dir.path / f, "\n");
    }
    (void)fs::write_file(dir.path / "cx.toml",
                         "[package]\nname = \"p\"\n[[bin]]\nname = \"gen\"\npath = \"tools/gen.cpp\"\n");
    const auto m = load_manifest(dir.path);
    REQUIRE_OK(m);
    const auto layout = scan_layout(*m);
    REQUIRE_OK(layout);
    const auto files = tools::package_files(*m, *layout);
    REQUIRE_OK(files);
    std::vector<std::string> names;
    for (const auto& f : *files) {
        names.push_back(f.lexically_relative(dir.path).generic_string());
    }
    CHECK(names == std::vector<std::string>{"examples/e.cpp", "include/p/p.hpp", "src/detail.h", "src/p.cpp",
                                            "tests/t.cpp", "tools/gen.cpp"});
    // Translation units: sources only, no headers.
    CHECK_EQ(tools::translation_units(*layout).size(), 4u);
}

TEST_CASE("tools: config lookup and regex escaping") {
    TempDir dir;
    (void)fs::create_directories(dir.path / "a" / "b");
    (void)fs::write_file(dir.path / "a" / ".clang-tidy", "Checks: '-*'\n");
    CHECK(tools::has_config(dir.path / "a" / "b", ".clang-tidy"));
    CHECK(!tools::has_config(dir.path / "a" / "b", ".clang-format-does-not-exist"));
    CHECK_EQ(tools::regex_escape("/home/me/my.app (1)/x+y"), "/home/me/my\\.app \\(1\\)/x\\+y");
}

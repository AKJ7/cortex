#include "test.hpp"

#include "cx/buildsys/compile_commands.hpp"
#include "cx/support/fs.hpp"

#include <filesystem>
#include <format>
#include <random>

using namespace cx;
using compile_commands::Action;
using compile_commands::Existing;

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

TEST_CASE("compile_commands: the decision for each setting and existing file") {
    // Wanted ("root" or a directory).
    CHECK(compile_commands::decide(true, Existing::Missing, false) == Action::Write);
    CHECK(compile_commands::decide(true, Existing::Ours, false) == Action::Write);
    CHECK(compile_commands::decide(true, Existing::Foreign, false) == Action::Warn);
    CHECK(compile_commands::decide(true, Existing::Foreign, true) == Action::Nothing); // warned once
    // "none".
    CHECK(compile_commands::decide(false, Existing::Missing, false) == Action::Nothing);
    CHECK(compile_commands::decide(false, Existing::Ours, false) == Action::Remove);
    CHECK(compile_commands::decide(false, Existing::Foreign, false) == Action::Nothing);
}

TEST_CASE("compile_commands: where the link goes") {
    const std::filesystem::path root = "/p";
    CHECK(compile_commands::link_dir("root", root) == std::optional{root});
    CHECK(!compile_commands::link_dir("none", root).has_value());
    CHECK_EQ(compile_commands::link_dir("editor/x", root)->generic_string(), "/p/editor/x");
    CHECK_EQ(compile_commands::link_dir("../up", root)->generic_string(), "/up");
}

TEST_CASE("compile_commands: links the build tree's file and leaves the user's alone") {
    TempDir tmp;
    const auto root = tmp.path;
    const auto target = root / "target";
    const auto debug = target / "debug" / "build";
    const auto release = target / "release" / "build";
    REQUIRE_OK(fs::write_file(debug / "compile_commands.json", "[\"debug\"]"));
    REQUIRE_OK(fs::write_file(release / "compile_commands.json", "[\"release\"]"));
    const auto link = root / "compile_commands.json";

    compile_commands::update(root, target, debug);
    auto content = fs::read_file(link);
    REQUIRE_OK(content);
    CHECK_EQ(*content, "[\"debug\"]");
    compile_commands::update(root, target, release);
    content = fs::read_file(link);
    REQUIRE_OK(content);
    CHECK_EQ(*content, "[\"release\"]");

    // A file of the user's stays as it is.
    REQUIRE_OK(fs::remove_file(link));
    REQUIRE_OK(fs::write_file(link, "mine"));
    compile_commands::update(root, target, debug);
    compile_commands::update(root, target, debug);
    content = fs::read_file(link);
    REQUIRE_OK(content);
    CHECK_EQ(*content, "mine");

    // No compile_commands.json in the build tree (Visual Studio): nothing happens.
    REQUIRE_OK(fs::remove_file(link));
    compile_commands::update(root, target, target / "vs" / "build");
    CHECK(!fs::exists(link));
}

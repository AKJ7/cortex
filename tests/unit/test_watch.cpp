/**
 * @file test_watch.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Tests for `cx watch` (roadmap 41): watched files, change detection, debouncing, commands.
 */
#include "test.hpp"

#include "cx/commands/watch.hpp"
#include "cx/project/manifest.hpp"
#include "cx/support/fs.hpp"

#include <chrono>
#include <filesystem>
#include <format>
#include <random>
#include <string>
#include <vector>

using namespace cx;

namespace {

struct TempDir {
    std::filesystem::path path;
    TempDir() {
        std::random_device rd;
        std::error_code ec;
        // Canonical, like the manifest's root: Windows' temp path may be an 8.3 short name.
        path = std::filesystem::weakly_canonical(std::filesystem::temp_directory_path(ec), ec) /
               std::format("cx-test-{:x}", rd());
        (void)fs::create_directories(path);
    }
    ~TempDir() { (void)fs::remove_all(path); }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
};

/// Sets a file's modification time explicitly, so tests don't depend on the clock's resolution.
void set_time(const std::filesystem::path& file, int seconds) {
    std::error_code ec;
    std::filesystem::last_write_time(file, std::filesystem::file_time_type{std::chrono::seconds{seconds}}, ec);
}

std::vector<std::string> names(const std::vector<std::filesystem::path>& files, const std::filesystem::path& root) {
    std::vector<std::string> out;
    for (const auto& f : files) {
        out.push_back(f.lexically_relative(root).generic_string());
    }
    return out;
}

} // namespace

TEST_CASE("watch: the files of a package, and what changed") {
    TempDir dir;
    for (const auto* file : {"src/main.cpp", "src/target/gen.cpp", "include/a.hpp", "proto/api.proto", "notes.txt",
                             "target/debug/app", "tests/t.cpp"}) {
        (void)fs::write_file(dir.path / file, "x");
        set_time(dir.path / file, 1000);
    }
    (void)fs::write_file(dir.path / "cx.toml", "[package]\nname = \"w\"\n[[generate]]\ncommand = [\"gen\"]\n"
                                               "inputs = [\"proto/*.proto\"]\noutputs = [\"api.h\"]\n");
    set_time(dir.path / "cx.toml", 1000);
    const auto m = load_manifest(dir.path);
    REQUIRE_OK(m);
    const auto spec = watch::spec_for({&*m}, dir.path);
    const auto before = watch::snapshot(spec);
    std::vector<std::filesystem::path> files;
    for (const auto& [file, stamp] : before) {
        files.push_back(file);
    }
    CHECK(names(files, dir.path) ==
          std::vector<std::string>{"cx.toml", "include/a.hpp", "proto/api.proto", "src/main.cpp", "tests/t.cpp"});

    // Modified (time only, then size only), added and removed files.
    set_time(dir.path / "src/main.cpp", 2000);
    (void)fs::write_file(dir.path / "include/a.hpp", "xy");
    set_time(dir.path / "include/a.hpp", 1000);
    (void)fs::write_file(dir.path / "include/b.hpp", "x");
    (void)fs::remove_file(dir.path / "tests/t.cpp");
    (void)fs::write_file(dir.path / "target/debug/other", "x"); // never watched
    const auto after = watch::snapshot(spec);
    CHECK(names(watch::changes(before, after), dir.path) ==
          std::vector<std::string>{"include/a.hpp", "include/b.hpp", "src/main.cpp", "tests/t.cpp"});
    CHECK(watch::changes(after, after).empty());
}

TEST_CASE("watch: debouncing with a fake clock") {
    using namespace std::chrono_literals;
    const watch::Debouncer::Clock::time_point t0{};
    watch::Debouncer debouncer{200ms};
    CHECK(!debouncer.ready(t0 + 1s));
    debouncer.change(t0);
    CHECK(!debouncer.ready(t0 + 100ms));
    debouncer.change(t0 + 150ms); // another change within 200 ms: one change, later
    CHECK(!debouncer.ready(t0 + 300ms));
    CHECK(debouncer.ready(t0 + 350ms));
    debouncer.reset();
    CHECK(!debouncer.pending());
    CHECK(!debouncer.ready(t0 + 10s));
}

TEST_CASE("watch: the commands to run") {
    using Commands = std::vector<std::vector<std::string>>;
    const auto plain = watch::commands({}, {});
    REQUIRE_OK(plain);
    CHECK(*plain == Commands{{"check"}});
    const auto direct = watch::commands({"run", "--", "--port", "8080"}, {});
    REQUIRE_OK(direct);
    CHECK(*direct == Commands{{"run", "--", "--port", "8080"}});
    const auto exec = watch::commands({}, {"cx fmt", "  test   parser "});
    REQUIRE_OK(exec);
    CHECK(*exec == Commands{{"fmt"}, {"test", "parser"}});
    CHECK_ERR(watch::commands({"build"}, {"cx test"}));
    CHECK_ERR(watch::commands({}, {"cx"}));
}

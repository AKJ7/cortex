/**
 * @file test_index_check.cpp
 *
 * @copyright Copyright (C) 2027 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Tests for `cx index check` and `cx index overlay`: symbols of libraries, linkers' messages, fingerprints,
 * the container's command line, and the files and entries that are written.
 */
#include "test.hpp"

#include "cx/commands/index_container.hpp"
#include "cx/commands/index_files.hpp"
#include "cx/commands/index_tools.hpp"
#include "cx/formats/ar.hpp"
#include "cx/formats/sha256.hpp"
#include "cx/registry/index.hpp"
#include "cx/registry/index_import.hpp"
#include "cx/resolve/semver.hpp"
#include "cx/support/fs.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <map>
#include <optional>
#include <random>
#include <set>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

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

    void write(const std::string& file, std::string_view text) const { (void)fs::write_file(path / file, text); }
};

/// An integer of `width` bytes.
std::string bytes_of(std::uint64_t value, std::size_t width, bool big_endian) {
    std::string out;
    for (std::size_t i = 0; i < width; ++i) {
        out += static_cast<char>((value >> (8 * (big_endian ? width - 1 - i : i))) & 0xffU);
    }
    return out;
}

/// A static library with one member.
std::string library(std::string_view name, std::string_view data, std::string_view magic = "!<arch>\n") {
    return std::format("{}{:<16}{:<12}{:<6}{:<6}{:<8}{:<10}`\n{}", magic, name, 0, 0, 0, 0, data.size(), data);
}

std::string symbols_of(const std::string& bytes) {
    const auto symbols = ar::symbols(bytes);
    if (!symbols) {
        return "error: " + symbols.error().message();
    }
    std::string out;
    for (const auto& symbol : *symbols) {
        out += std::format("{}@{} ", symbol.name, symbol.member);
    }
    return out;
}

std::string missing(std::string_view output) {
    std::string out;
    for (const auto& symbol : index_tools::undefined_symbols(output)) {
        out += symbol.name + "(";
        for (const auto& user : symbol.users) {
            out += user + ",";
        }
        out += ")";
    }
    return out;
}

registry::IndexVersion entry_of(const std::string& text) {
    const auto parsed = registry::parse_index_file(text, "reef", "reef");
    return parsed && !parsed->empty() ? parsed->front() : registry::IndexVersion{};
}

const std::string kEntry =
    "[[version]]\nversion = \"1.0.0\"\nbuild = \"cmake\"\nchecksum = \"sha256:" + std::string(64, 'a') +
    "\"\nurl = \"https://example.org/reef-1.0.0.tar.gz\"\n";

} // namespace

TEST_CASE("ar: the symbol index as GNU, Microsoft and BSD tools write it") {
    const std::string names{"foo\0_Zbar\0", 10};
    const auto gnu32 = bytes_of(2, 4, true) + bytes_of(100, 4, true) + bytes_of(200, 4, true) + names;
    CHECK_EQ(symbols_of(library("/", gnu32)), std::string{"foo@100 _Zbar@200 "});
    CHECK_EQ(symbols_of(library("/", gnu32, "!<thin>\n")), std::string{"foo@100 _Zbar@200 "});
    const auto gnu64 = bytes_of(2, 8, true) + bytes_of(100, 8, true) + bytes_of(200, 8, true) + names;
    CHECK_EQ(symbols_of(library("/SYM64/", gnu64)), std::string{"foo@100 _Zbar@200 "});
    const auto bsd = bytes_of(16, 4, false) + bytes_of(0, 4, false) + bytes_of(100, 4, false) + bytes_of(4, 4, false) +
                     bytes_of(200, 4, false) + bytes_of(names.size(), 4, false) + names;
    CHECK_EQ(symbols_of(library("__.SYMDEF", bsd)), std::string{"foo@100 _Zbar@200 "});
    // Apple's ar puts the member's name in front of its data.
    CHECK_EQ(symbols_of(library("#1/20", std::string{"__.SYMDEF SORTED\0\0\0\0", 20} + bsd)),
             std::string{"foo@100 _Zbar@200 "});
    CHECK_EQ(symbols_of("!<arch>\n"), std::string{});
    CHECK_EQ(symbols_of(library("foo.o/", "data")), std::string{});
}

TEST_CASE("ar: damaged libraries are errors") {
    CHECK_ERR(ar::symbols("MZ"));
    CHECK_ERR(ar::symbols("!<arch>\nshort"));
    CHECK_ERR(ar::symbols(library("/", "ab")));
    CHECK_ERR(ar::symbols(library("/", bytes_of(0xffffffff, 4, true))));
    CHECK_ERR(ar::symbols(library("/", bytes_of(1, 4, true) + bytes_of(8, 4, true) + "endless")));
    CHECK_ERR(ar::symbols(library("__.SYMDEF", bytes_of(0xfffffff8, 4, false) + "x")));
    CHECK_ERR(ar::symbols(library("__.SYMDEF", bytes_of(8, 4, false) + bytes_of(99, 4, false) + bytes_of(1, 4, false) +
                                                   bytes_of(2, 4, false) + std::string{"a\0", 2})));
    // Many symbols that share one long name would take far more memory than the file.
    std::string pairs;
    for (int i = 0; i < 1000; ++i) {
        pairs += bytes_of(0, 4, false) + bytes_of(8, 4, false);
    }
    CHECK_ERR(ar::symbols(library("__.SYMDEF", bytes_of(pairs.size(), 4, false) + pairs + bytes_of(1001, 4, false) +
                                                   std::string(1000, 'a') + std::string(1, '\0'))));
}

TEST_CASE("index check: one symbol pulls in each object, and only one that a single object defines") {
    const std::vector<std::vector<ar::Symbol>> libraries{
        {{"inline_helper", 10}, {"foo", 10}, {"inline_helper", 20}, {"bar", 20}, {"baz", 20}},
        {{"main", 10}, {"unused", 10}, {"shared", 30}, {"has,comma", 40}, {"fine", 40}},
        {{"shared", 10}}};
    const std::vector<std::string> expected{"foo", "bar", "fine"};
    CHECK_EQ(index_tools::pulling_symbols(libraries), expected);
}

TEST_CASE("index check: undefined symbols in the words of each linker") {
    CHECK_EQ(missing("/usr/bin/ld: libreef.a(reef.c.o): in function `reef':\n"
                     "/src/reef.c:2:(.text+0x5): undefined reference to `coral'\n"
                     "/usr/bin/ld: /src/wave.c:9:(.text+0x9): undefined reference to `coral'\n"
                     "collect2: error: ld returned 1 exit status\n"),
             std::string{"coral(reef.c,wave.c,)"});
    CHECK_EQ(missing("ld.lld: error: undefined symbol: ns::coral(int)\n>>> referenced by reef.c:2 (/src/reef.c:2)\n"
                     ">>>               reef.c.o:(reef) in archive libreef.a\n"),
             std::string{"ns::coral(int)(reef.c,)"});
    CHECK_EQ(missing("Undefined symbols for architecture arm64:\n  \"_coral\", referenced from:\n"
                     "      _reef in libreef.a[2](reef.c.o)\nld: symbol(s) not found for architecture arm64\n"),
             std::string{"_coral(reef.c,)"});
    CHECK_EQ(
        missing("reef.lib(reef.obj) : error LNK2019: unresolved external symbol coral referenced in function reef\n"
                "x.exe : fatal error LNK1120: 1 unresolved externals\n"),
        std::string{"coral(reef,)"});
    CHECK_EQ(missing("reef.c:2:1: error: expected ';'\n"), std::string{});
}

TEST_CASE("index check: a fingerprint changes with everything a result depends on") {
    const TempDir dir;
    const auto overlay = sha256_hex("one");
    const auto reef =
        kEntry + "[version.dependencies]\nmoss = \"^1\"\n[version.overlay]\n\"CMakeLists.txt\" = \"sha256:" + overlay +
        "\"\n";
    const auto restore = [&] {
        dir.write("re/ef/reef", reef);
        dir.write("mo/ss/moss", kEntry + "[version.dependencies]\nsand = \"^1\"\n");
        dir.write("sa/nd/sand", kEntry);
        dir.write("other/x", "");
        dir.write("overlays/reef/1.0.0/CMakeLists.txt", "one");
    };
    restore();
    index_tools::CheckOptions options{.index = dir.path, .name = "reef", .version = *Version::parse("1.0.0")};
    index_tools::CheckSetup setup{.compiler = "gcc 15", .platform = "linux-x86_64", .cx_version = "1.0.0"};
    std::set<std::string> seen;
    const auto hash = [&] { return index_tools::check_fingerprint(options, setup).value_or("none"); };
    const auto first = hash();
    CHECK_EQ(first.size(), 64UZ);
    seen.insert(first);
    const auto is_new = [&] { return seen.insert(hash()).second; };

    dir.write("overlays/reef/1.0.0/CMakeLists.txt", "two");
    CHECK(is_new());
    restore();
    dir.write("re/ef/reef", reef + "# a comment changes nothing\n");
    CHECK_EQ(hash(), first);
    dir.write("sa/nd/sand", kEntry + "options = { A = \"1\" }\n"); // a dependency's dependency
    CHECK(is_new());
    restore();
    CHECK_EQ(hash(), first);

    setup.compiler = "gcc 16";
    CHECK(is_new());
    setup.cx_version = "1.0.1";
    CHECK(is_new());
    setup.platform = "macos-aarch64";
    CHECK(is_new());
    options.profiles = {"debug"};
    CHECK(is_new());
    options.header = "";
    CHECK(is_new());
    options.header = "reef.h";
    CHECK(is_new());
    options.target = "aarch64-linux-gnu";
    CHECK(is_new());
    options.feature_sets = true;
    CHECK(is_new());
    options.link_all = true;
    CHECK(is_new());
    options.isolated = true;
    CHECK(is_new());
    options.image = "other";
    CHECK(is_new());
    // What can't be told isn't remembered.
    setup.compiler = "";
    CHECK_ERR(index_tools::check_fingerprint(options, setup));
}

TEST_CASE("index check: the container has no network and runs as the user") {
    const index_tools::ContainerRun run{.cx = "/opt/cx",
                                        .arguments = {"build", "--offline"},
                                        .cwd = "/tmp/work",
                                        .writable = {"/tmp/work"},
                                        .readable = {"/home/u/index"},
                                        .env = {{"CX_OFFLINE", "1"}},
                                        .user = std::pair{1000U, 100U}};
    const auto line = [&](const std::string& program) {
        std::string out;
        for (const auto& word :
             index_tools::container_command({.program = program, .image = "img", .label = "", .id = ""}, run)) {
            out += word + " ";
        }
        return out;
    };
    const auto podman = line("podman");
    CHECK(podman.starts_with("podman run --rm "));
    CHECK(podman.contains(" --network=none "));
    CHECK(podman.contains(" --userns=keep-id --user=1000:100 "));
    CHECK(podman.contains(" --mount=type=bind,source=/opt/cx,target=/usr/local/bin/cx,readonly "));
    CHECK(podman.contains(" --mount=type=bind,source=/tmp/work,target=/tmp/work "));
    CHECK(podman.contains(" --mount=type=bind,source=/home/u/index,target=/home/u/index,readonly "));
    CHECK(podman.contains(" --env=CX_OFFLINE=1 "));
    CHECK(podman.ends_with(" --workdir=/tmp/work --entrypoint=/usr/local/bin/cx img build --offline "));
    const auto docker = line("docker");
    CHECK(docker.starts_with("docker run --rm "));
    CHECK(docker.contains(" --network=none "));
    CHECK(docker.contains(" --user=1000:100 "));
    CHECK(!docker.contains("--userns"));
    CHECK(index_tools::container_recipe().contains("@sha256:"));
}

TEST_CASE("index check: a download during an isolated build is found in the package's CMake") {
    const TempDir dir;
    dir.write("CMakeLists.txt", "project(x)\n  FetchContent_MakeAvailable(bar)\n");
    const auto root = dir.path.generic_string();
    const auto use = index_tools::find_network_use(
        "fatal: unable to access 'https://x.org/': Could not resolve host: x.org\n"
        "CMake Error at /usr/share/cmake/Modules/FetchContent.cmake:1918 (message):\n"
        "Call Stack (most recent call first):\n"
        "  /usr/share/cmake/Modules/FetchContent.cmake:1609 (__FetchContent_populateSubbuild)\n  " +
            root + "/CMakeLists.txt:2 (FetchContent_MakeAvailable)\n",
        dir.path);
    REQUIRE(use.has_value());
    CHECK_EQ(use->place, std::string{"CMakeLists.txt:2"});
    CHECK_EQ(use->command, std::string{"FetchContent_MakeAvailable(bar)"});
    CHECK(!index_tools::find_network_use("error: expected ';'\n", dir.path));
}

TEST_CASE("index overlay: the text of each shape") {
    using index_tools::OverlayShape;
    CHECK_EQ(index_tools::overlay_text({.target = "reef", .includes = {"include"}, .threads = true}),
             std::string{"# Upstream has no CMake project cx can use; this library is headers only.\n"
                         "cmake_minimum_required(VERSION 3.16)\nproject(reef LANGUAGES CXX)\n"
                         "find_package(Threads REQUIRED)\nadd_library(reef INTERFACE)\n"
                         "add_library(reef::reef ALIAS reef)\n"
                         "target_include_directories(reef INTERFACE \"${CMAKE_CURRENT_SOURCE_DIR}/include\")\n"
                         "target_link_libraries(reef INTERFACE Threads::Threads)\n"});
    CHECK_EQ(index_tools::overlay_text({.shape = OverlayShape::Sources,
                                        .target = "reef",
                                        .c = true,
                                        .cxx = false,
                                        .sources = {"src/a.c", "src/b c.c"},
                                        .includes = {"."},
                                        .math = true}),
             std::string{"# Upstream has no CMake project cx can use, so the sources are listed here.\n"
                         "cmake_minimum_required(VERSION 3.16)\nproject(reef LANGUAGES C)\n"
                         "add_library(reef STATIC\n    src/a.c\n    \"src/b c.c\")\n"
                         "add_library(reef::reef ALIAS reef)\n"
                         "target_include_directories(reef PUBLIC \"${CMAKE_CURRENT_SOURCE_DIR}\")\n"
                         "if(UNIX)\n    target_link_libraries(reef PUBLIC m)\nendif()\n"});
    CHECK(index_tools::overlay_text(
              {.shape = OverlayShape::Subdirectory, .target = "reef", .c = true, .subdirectory = "build/cmake"})
              .ends_with("project(reef-top LANGUAGES C CXX)\nadd_subdirectory(build/cmake)\n"));
}

TEST_CASE("index bump: the sources an overlay lists") {
    const std::vector<std::string> expected{"src/a.c", "src/b.cpp", "src/c.cc"};
    CHECK_EQ(
        index_tools::listed_sources("set(S src/a.c)\nadd_library(x STATIC ${S} ${CMAKE_CURRENT_SOURCE_DIR}/src/b.cpp)\n"
                                    "target_sources(x PRIVATE ./src/c.cc x.h ${DIR}/d.c)\nadd_executable(t t.c)\n"),
        expected);
    CHECK(index_tools::listed_sources("add_library(x").empty());
}

TEST_CASE("index overlay: an entry gets its checksums and keeps everything else") {
    const auto text =
        "# notes\n" + kEntry +
        "link-all = false # its users define the rest\n\n[version.dependencies]\nmoss = \"^1\"\n\n" +
        "[[version]]\nversion = \"2.0.0\"\nbuild = \"cmake\"\nchecksum = \"sha256:" + std::string(64, 'b') +
        "\"\nurl = \"https://example.org/2\"\n";
    auto entry = entry_of(text);
    CHECK_EQ(entry.link_all, std::optional{false});
    CHECK_EQ(entry.version.to_string(), std::string{"1.0.0"});
    entry.targets = {"reef::reef"};
    entry.overlay = {{"CMakeLists.txt", "sha256:" + std::string(64, 'c')}};
    const auto edited = index_tools::edit_overlay_fields(text, entry, "reef");
    REQUIRE_OK(edited);
    CHECK(edited->contains("link-all = false # its users define the rest\ntargets = [\"reef::reef\"]\n"));
    CHECK(edited->contains("[version.overlay]\n\"CMakeLists.txt\" = \"sha256:" + std::string(64, 'c') + "\"\n"));
    CHECK(edited->starts_with("# notes\n"));
    const auto both = registry::parse_index_file(*edited, "reef", "reef");
    REQUIRE_OK(both);
    REQUIRE(both->size() == 2);
    CHECK((*both)[1].overlay.empty());
    CHECK_EQ((*both)[0].dependencies.size(), 1UZ);
    // Again with another checksum: nothing is added twice.
    entry.overlay["CMakeLists.txt"] = "sha256:" + std::string(64, 'd');
    const auto again = index_tools::edit_overlay_fields(*edited, entry, "reef");
    REQUIRE_OK(again);
    CHECK_EQ(again->size(), edited->size());
    CHECK(!again->contains(std::string(64, 'c')));
    entry.version = *Version::parse("3.0.0");
    CHECK_ERR(index_tools::edit_overlay_fields(text, entry, "reef"));
}

TEST_CASE("index entries: link-all is written as it was read") {
    auto entry = entry_of(kEntry);
    CHECK(!entry.link_all);
    CHECK(!registry::serialize_index_version(entry).contains("link-all"));
    entry.link_all = false;
    const auto text = registry::serialize_index_version(entry);
    CHECK(text.contains("link-all = false\n"));
    CHECK_EQ(entry_of(text).link_all, std::optional{false});
}

TEST_CASE("index import: missing dependencies come before what needs them, each once") {
    const std::map<std::string, std::vector<std::string>> ports{
        {"app", {"left", "right", "known"}}, {"left", {"base"}}, {"right", {"base", "gone"}}, {"base", {"app"}}};
    const auto read = [&](const std::string& name) -> Result<registry::Recipe> {
        const auto port = ports.find(name);
        if (port == ports.end()) {
            return fail("no port `{}`", name);
        }
        registry::Recipe recipe;
        recipe.name = name;
        for (const auto& dep : port->second) {
            recipe.entry.dependencies.emplace_back().name = dep;
            recipe.origins.emplace(dep, dep);
        }
        return recipe;
    };
    const auto order =
        registry::missing_dependencies({"app"}, read, [](const std::string& name) { return name == "known"; });
    const auto at = [&](std::string_view name) { return std::ranges::find(order, name) - order.begin(); };
    CHECK_EQ(order.size(), 4UZ);
    CHECK(at("base") < at("left"));
    CHECK(at("base") < at("right"));
    CHECK(at("gone") < at("right"));
    CHECK(!std::ranges::contains(order, "app"));
}
